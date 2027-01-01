#include "gpu.hpp"
#include "cavlc_codes.hpp"
#include "profile.hpp"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
template<class T> T info(VkStructureType type) {
    T result{};
    result.sType = type;
    return result;
}

bool envFlag(const char* name) {
#ifdef _MSC_VER
    char* value = nullptr;
    std::size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || !value) return false;
    const bool set = value[0] != '\0';
    std::free(value);
    return set;
#else
    const char* value = std::getenv(name);
    return value && value[0] != '\0';
#endif
}

void check(VkResult result, const char* operation) {
    if (result != VK_SUCCESS)
        throw std::runtime_error(std::string(operation) + " failed with VkResult " + std::to_string(result));
}

constexpr auto hostMemory = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
constexpr auto deviceMemory = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
constexpr auto storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr auto transferSrc = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
constexpr auto transferDst = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr std::uint32_t bindings = 17; // 14 = BAux, 15/16 = CABAC state/byte buffers

struct Buffer {
    VkBuffer handle{};
    VkDeviceMemory memory{};
    VkDeviceSize size{};
    void* mapped{};
};

enum Stage { Pyramid, HalfPel, Motion, Spatial, OlderReferences, Residual, FlatIntra, MbFlags, Deblock, MbEntropy, Entropy, Scan, Assemble, StageCount };
constexpr std::array<const char*, StageCount> shaderNames{"pyramid", "halfpel", "motion", "spatial", "older_references", "residual", "flat_intra", "mb_flags",
    "deblock", "mb_entropy", "entropy", "scan", "assemble"};
static_assert(sizeof(FrameConfig) == 32 * sizeof(std::uint32_t));

std::uint32_t pairedSlotWords(const FrameConfig& c) {
    return macroblockSlotWords * c.mbWidth * c.sliceRows;
}

// SHADER-ABI: an IDR frame is emitted as one whole-picture slice so that
// reconstructed above/above-left samples are intra predictors available to
// the decoder.  Reserve the entire frame's macroblock body capacity in that
// single slice slot.
std::uint32_t idrSlotWords(const FrameConfig& c) {
    return macroblockSlotWords * c.mbWidth * c.mbHeight;
}

constexpr std::uint32_t parallelMetaWords = 12;
std::uint32_t parallelSummaryWords(std::uint32_t slotWords) { return (slotWords + 15) / 16; }

// Extra Slices-buffer regions used by the parallel CAVLC assembly: raw RBSP,
// chunk summaries, per-slice metadata and per-macroblock bit offsets.
VkDeviceSize parallelBytes(const FrameConfig& c, std::uint32_t slotWords, std::uint32_t sliceCount) {
    std::uint64_t records = std::uint64_t(sliceCount) + 1u;
    std::uint64_t finalBytes = std::uint64_t(slotWords) * 4u * records;
    std::uint64_t extra = (std::uint64_t(parallelSummaryWords(slotWords)) * records +
                           std::uint64_t(parallelMetaWords) * records +
                           std::uint64_t(c.mbWidth) * c.mbHeight) * 4u;
    return 2u * finalBytes + extra;
}
}

struct EncoderGpu::Impl {
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceMemoryProperties memoryProperties{};
    VkDevice device{};
    VkQueue queue{};
    std::uint32_t queueFamily{}, timestampBits{};
    VkDescriptorSetLayout setLayout{};
    VkPipelineLayout pipelineLayout{};
    VkDescriptorPool descriptorPool{};
    std::vector<VkDescriptorSet> sets;
    VkDeviceSize frameBytes{}, referenceStride{};
    std::uint32_t referenceSlots{};
    std::uint32_t anchorCounter{}, decodeFrameNum{}; // B pictures do not increment frame_num
    std::array<VkPipeline, StageCount> pipelines{};
    VkPipeline frameDeblock{};
    VkPipeline sliceOffsets{}, sliceBodies{}, sliceEpb[3]{}, cabac{}, repack{}, parityCounts{}, parityWave{};
    bool parallelCapable{};
    bool conditionalRendering{};
    PFN_vkCmdBeginConditionalRenderingEXT beginConditionalRendering{};
    PFN_vkCmdEndConditionalRenderingEXT endConditionalRendering{};
    VkCommandPool commandPool{};
    VkCommandBuffer commands{};
    VkFence fence{};
    VkQueryPool timestamps{};

    enum Resource { Upload, Source, Recon, Coefficients, Slices, Records, Output, Rate, Tables,
                    Vectors, Filtered, QuarterLuma, Syntax, Bodies, BAux, CabacStates, CabacBytes,
                    ReadRecon, ResourceCount };
    std::array<Buffer, ResourceCount> buffers{};
#ifdef WX_RING
    static constexpr unsigned ringSlots = 6;
    bool ringActive = false;
    std::vector<Buffer> ringUploads, ringSources, ringOutputs;
    std::vector<VkCommandBuffer> ringCommands;
    std::vector<VkFence> ringFences;
    std::vector<char> deferredCopy;
    EncodedFrame deferred{};
    bool haveDeferred = false;
    unsigned ringIndex = 0;
#endif

    ~Impl() {
        if (device) {
            vkDeviceWaitIdle(device);
#ifdef WX_RING
            if (ringActive) for (auto f : ringFences) if (f) vkDestroyFence(device, f, nullptr);
            else
#endif
            if (fence) vkDestroyFence(device, fence, nullptr);
            if (timestamps) vkDestroyQueryPool(device, timestamps, nullptr);
            if (commandPool) vkDestroyCommandPool(device, commandPool, nullptr);
            for (auto pipeline : pipelines) if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
            if (sliceOffsets) vkDestroyPipeline(device, sliceOffsets, nullptr);
            if (sliceBodies) vkDestroyPipeline(device, sliceBodies, nullptr);
            for (auto pipeline : sliceEpb) if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
            if (frameDeblock) vkDestroyPipeline(device, frameDeblock, nullptr);
            if (cabac) vkDestroyPipeline(device, cabac, nullptr);
            if (parityWave) vkDestroyPipeline(device, parityWave, nullptr);
            if (descriptorPool) vkDestroyDescriptorPool(device, descriptorPool, nullptr);
            if (pipelineLayout) vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
            if (setLayout) vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
            for (std::size_t i = 0; i < buffers.size(); ++i) {
#ifdef WX_RING
                if (ringActive && (i == Upload || i == Source || i == Output)) continue;
#endif
                const auto& b = buffers[i];
                if (b.mapped) vkUnmapMemory(device, b.memory);
                if (b.handle) vkDestroyBuffer(device, b.handle, nullptr);
                if (b.memory) vkFreeMemory(device, b.memory, nullptr);
            }
#ifdef WX_RING
            if (ringActive) {
                for (auto* group : {&ringUploads, &ringSources, &ringOutputs})
                    for (const auto& b : *group) {
                        if (b.mapped) vkUnmapMemory(device, b.memory);
                        if (b.handle) vkDestroyBuffer(device, b.handle, nullptr);
                        if (b.memory) vkFreeMemory(device, b.memory, nullptr);
                    }
            }
#endif
            vkDestroyDevice(device, nullptr);
        }
        if (instance) vkDestroyInstance(instance, nullptr);
    }

    void createBuffer(Resource resource, VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags flags) {
        auto& buffer = buffers[resource];
        buffer.size = size;
        auto desc = info<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        desc.size = size;
        desc.usage = usage;
        desc.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        check(vkCreateBuffer(device, &desc, nullptr, &buffer.handle), "vkCreateBuffer");
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, buffer.handle, &req);
        std::uint32_t chosen = memoryProperties.memoryTypeCount;
        for (std::uint32_t i = 0; i < memoryProperties.memoryTypeCount; ++i) {
            auto type = memoryProperties.memoryTypes[i].propertyFlags;
            if ((req.memoryTypeBits & (1u << i)) && (type & flags) == flags) {
                chosen = i;
                break;
            }
        }
        if (chosen == memoryProperties.memoryTypeCount) throw std::runtime_error("No compatible Vulkan memory type");
        auto allocation = info<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        allocation.allocationSize = req.size;
        allocation.memoryTypeIndex = chosen;
        check(vkAllocateMemory(device, &allocation, nullptr, &buffer.memory), "vkAllocateMemory");
        check(vkBindBufferMemory(device, buffer.handle, buffer.memory, 0), "vkBindBufferMemory");
        if (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
            check(vkMapMemory(device, buffer.memory, 0, VK_WHOLE_SIZE, 0, &buffer.mapped), "vkMapMemory");
    }

    void selectDevice() {
        std::uint32_t count = 0;
        check(vkEnumeratePhysicalDevices(instance, &count, nullptr), "vkEnumeratePhysicalDevices");
        std::vector<VkPhysicalDevice> devices(count);
        check(vkEnumeratePhysicalDevices(instance, &count, devices.data()), "vkEnumeratePhysicalDevices");
        int highestScore = 0;
        for (auto candidate : devices) {
            VkPhysicalDeviceProperties p{};
            vkGetPhysicalDeviceProperties(candidate, &p);
            if (p.apiVersion < VK_API_VERSION_1_1 || p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ||
                p.limits.maxPerStageDescriptorStorageBuffers < bindings || p.limits.maxDescriptorSetStorageBuffers < bindings)
                continue;
            std::uint32_t families = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families, nullptr);
            std::vector<VkQueueFamilyProperties> queues(families);
            vkGetPhysicalDeviceQueueFamilyProperties(candidate, &families, queues.data());
            for (std::uint32_t i = 0; i < families; ++i) {
                const auto& q = queues[i];
                if (!(q.queueFlags & VK_QUEUE_COMPUTE_BIT) || !q.queueCount) continue;
                int score = 1 + 4 * (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) +
                    2 * (q.timestampValidBits != 0) + ((q.queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0);
                if (score > highestScore) {
                    highestScore = score;
                    physical = candidate;
                    properties = p;
                    queueFamily = i;
                    timestampBits = q.timestampValidBits;
                }
            }
        }
        if (!physical) throw std::runtime_error("No suitable Vulkan 1.1 GPU compute device");
        vkGetPhysicalDeviceMemoryProperties(physical, &memoryProperties);
    }

    std::filesystem::path shaderDirectory;

    VkPipeline makePipeline(const char* name) {
        auto path = shaderDirectory / (std::string(name) + ".spv");
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) throw std::runtime_error("Could not open " + path.string());
        auto size = static_cast<std::streamoff>(file.tellg());
        if (size <= 0 || size % 4) throw std::runtime_error("Invalid SPIR-V size in " + path.string());
        std::vector<std::uint32_t> code(static_cast<std::size_t>(size / 4));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(code.data()), size)) throw std::runtime_error("Could not read " + path.string());
        auto shader = info<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        shader.codeSize = static_cast<std::size_t>(size);
        shader.pCode = code.data();
        VkShaderModule module{};
        check(vkCreateShaderModule(device, &shader, nullptr, &module), "vkCreateShaderModule");
        auto desc = info<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
        desc.stage = info<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        desc.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        desc.stage.module = module;
        desc.stage.pName = "main";
        desc.layout = pipelineLayout;
        VkPipeline pipeline{};
        auto result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &desc, nullptr, &pipeline);
        vkDestroyShaderModule(device, module, nullptr);
        check(result, name);
        return pipeline;
    }

    void init(const FrameConfig& c, bool readRecon, bool timestampsEnabled) {
#ifdef WX_RING
        // DETERMINISM: the async ring lets several submissions share scratch
        // buffers (Coefficients, Slices, Vectors, Syntax, Bodies, BAux, CABAC
        // areas) and the reference pool, with no cross-submission memory
        // barriers.  Vulkan only orders commands *within* a submission;
        // separate vkQueueSubmit calls on one queue may overlap and race on
        // those buffers.  Serialize every frame on the single compute queue:
        // submit one command buffer, wait on its fence before the host writes
        // the next frame or reads the previous result, and keep all scratch
        // resource ownership inside that one submission.  This also makes the
        // two-pass probes and reconstruction reads deterministic.
        ringActive = false;
        (void)readRecon;
        (void)timestampsEnabled;
        RT("init: ringActive disabled (deterministic serialized queue)");
#endif
        auto app = info<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
        app.pApplicationName = "Vk264";
        app.apiVersion = VK_API_VERSION_1_1;
        auto instanceInfo = info<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
        instanceInfo.pApplicationInfo = &app;
        check(vkCreateInstance(&instanceInfo, nullptr, &instance), "vkCreateInstance");
        selectDevice();
        float priority = 1.0f;
        auto queueInfo = info<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        queueInfo.queueFamilyIndex = queueFamily;
        queueInfo.queueCount = 1;
        queueInfo.pQueuePriorities = &priority;
        std::uint32_t extensionCount = 0;
        check(vkEnumerateDeviceExtensionProperties(physical, nullptr, &extensionCount, nullptr),
              "vkEnumerateDeviceExtensionProperties");
        std::vector<VkExtensionProperties> extensions(extensionCount);
        check(vkEnumerateDeviceExtensionProperties(physical, nullptr, &extensionCount, extensions.data()),
              "vkEnumerateDeviceExtensionProperties");
        for (const auto& ext : extensions)
            if (std::strcmp(ext.extensionName, VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME) == 0)
                conditionalRendering = true;
        const char* enabledExtension = VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME;
        auto condFeatures = info<VkPhysicalDeviceConditionalRenderingFeaturesEXT>(
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT);
        condFeatures.conditionalRendering = VK_TRUE;
        auto deviceInfo = info<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        deviceInfo.queueCreateInfoCount = 1;
        deviceInfo.pQueueCreateInfos = &queueInfo;
        if (conditionalRendering) {
            deviceInfo.pNext = &condFeatures;
            deviceInfo.enabledExtensionCount = 1;
            deviceInfo.ppEnabledExtensionNames = &enabledExtension;
        }
        check(vkCreateDevice(physical, &deviceInfo, nullptr, &device), "vkCreateDevice");
        vkGetDeviceQueue(device, queueFamily, 0, &queue);
        if (conditionalRendering) {
            beginConditionalRendering = reinterpret_cast<PFN_vkCmdBeginConditionalRenderingEXT>(
                vkGetDeviceProcAddr(device, "vkCmdBeginConditionalRenderingEXT"));
            endConditionalRendering = reinterpret_cast<PFN_vkCmdEndConditionalRenderingEXT>(
                vkGetDeviceProcAddr(device, "vkCmdEndConditionalRenderingEXT"));
            if (!beginConditionalRendering || !endConditionalRendering)
                throw std::runtime_error("Missing VK_EXT_conditional_rendering entry points");
        }

        VkDeviceSize sourceSize = (VkDeviceSize(c.width) * c.height * 3 / 2 + 3) & ~VkDeviceSize(3);
        VkDeviceSize mbCount = VkDeviceSize(c.mbWidth) * c.mbHeight;
        VkDeviceSize scratchSize = VkDeviceSize(c.slotWords) * 4 * (c.sliceCount + 1);
        bool paired = c.sliceRows >= 2 && c.partitions == 0 && (c.gop > 1 || (c.aq & (1u << 22)) != 0u);
        parallelCapable = paired;
        if (paired)
            scratchSize = std::max(scratchSize, VkDeviceSize(pairedSlotWords(c)) * 4 * ((c.mbHeight + c.sliceRows - 1) / c.sliceRows + 1));
        // SHADER-ABI: IDR frames collapse to one slice; reserve enough scratch
        // words for the whole frame in that one slot (two records: AUD/SPS/PPS
        // plus the picture slice).
        if (c.gop > 1u || (c.aq & (1u << 22)) != 0u)
            scratchSize = std::max(scratchSize, VkDeviceSize(idrSlotWords(c)) * 4 * 2);
        if (parallelCapable) {
            scratchSize = std::max(scratchSize, parallelBytes(c, c.slotWords, c.sliceCount));
            if (paired)
                scratchSize = std::max(scratchSize, parallelBytes(c, pairedSlotWords(c), (c.mbHeight + c.sliceRows - 1) / c.sliceRows));
            if (c.gop > 1u || (c.aq & (1u << 22)) != 0u) scratchSize = std::max(scratchSize, parallelBytes(c, idrSlotWords(c), 1));
        }
#ifdef WX_RING
        auto createRing = [&](Resource r, std::vector<Buffer>& out, VkDeviceSize size,
                              VkBufferUsageFlags usage, VkMemoryPropertyFlags flags) {
            for (unsigned i = 0; i < ringSlots; ++i) {
                createBuffer(r, size, usage, flags);
                out.push_back(buffers[r]);
            }
            buffers[r] = out[0];
        };
        if (ringActive) {
            createRing(Upload, ringUploads, sourceSize, transferSrc, hostMemory);
            createRing(Source, ringSources, sourceSize, storage | transferDst, deviceMemory);
        } else
#endif
        {
            createBuffer(Upload, sourceSize, transferSrc, hostMemory);
            createBuffer(Source, sourceSize, storage | transferDst, deviceMemory);
        }
        frameBytes = mbCount * 384;
        auto alignment = std::max<VkDeviceSize>(4, properties.limits.minStorageBufferOffsetAlignment);
        referenceStride = ((frameBytes + alignment - 1) / alignment) * alignment;
        // +1 extra slot: non-reference B pictures write reconstruction to a
        // scratch slot so they never overwrite an anchor reference.
        auto referenceBytes = referenceStride * (c.references + 2);
        if (referenceBytes > properties.limits.maxStorageBufferRange)
            throw std::runtime_error("The requested reference pool exceeds this GPU's storage-buffer range");
        createBuffer(Recon, referenceBytes, storage | transferSrc, deviceMemory);
        createBuffer(Coefficients, mbCount * 432 * 4, storage, deviceMemory);
        createBuffer(Slices, scratchSize, storage | transferDst, deviceMemory);
        createBuffer(Records, 8 * (c.sliceCount + 1), storage, deviceMemory);
#ifdef WX_RING
        if (ringActive) createRing(Output, ringOutputs, scratchSize + 16, storage, hostMemory);
        else
#endif
        {
            createBuffer(Output, scratchSize + 16, storage, hostMemory);
        }
        RT("init: buffers done");
        // SHADER-ABI: RateState grew from 3 to 9 ints for the QP-normalised
        // complexity controller; it is a storage buffer, so FrameConfig and
        // the 128-byte push-constant ABI are unchanged.
        // RateState must start zeroed: dupMode/complexity trackers are
        // cumulative shader state and Vulkan does not initialise memory.
        // Keep it host-visible so it can be cleared deterministically.
        createBuffer(Rate, 9 * sizeof(std::int32_t), storage, hostMemory);
        // B side channel: 16 config words, host-written per picture.
        createBuffer(BAux, (16 + 2u * mbCount) * sizeof(std::uint32_t),
                     storage | transferDst |
                         (conditionalRendering ? VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT : 0u),
                     deviceMemory); // [0..16) B config, [16+mb) parity intra counts, [16+2mb) pass-0 intra flags
        createBuffer(Tables, sizeof(cavlcCodes), storage, hostMemory);
        createBuffer(Vectors, mbCount * 11 * 16, storage, deviceMemory); // MATCH_STRIDE(9) + seed region + parity prev-frame mvr mirror, 16B/entry
        createBuffer(Filtered, VkDeviceSize(c.mbWidth * 16 + 8) * (c.mbHeight * 16 + 8) * 4, storage, deviceMemory);
        createBuffer(QuarterLuma, mbCount * 16 * 4, storage, deviceMemory);
        createBuffer(Syntax, paired ? mbCount * 8 : 8, storage, deviceMemory);
        createBuffer(Bodies, paired ? mbCount * macroblockSlotWords * 4 : 4, storage, deviceMemory);
        // CABAC work areas: one 460-context state block per slice, and a
        // byte block per slice sized to the largest slice this config can
        // emit (whole-frame IDR slot or paired-slice slots, whichever is
        // bigger). The shader strides by pc.slotWords*4 per slot.
        createBuffer(CabacStates, 4ull * 460u * (c.sliceCount + 1u), storage | transferDst, deviceMemory);
        {
            VkDeviceSize cabacBytes = 4ull * 4096u * (c.sliceCount + 1u);
            if ((c.aq & (1u << 20)) != 0u) {
                const VkDeviceSize idrBytes = VkDeviceSize(idrSlotWords(c)) * 4u * 2u;
                const std::uint32_t pairedSlices =
                    (c.mbHeight + std::max(1u, c.sliceRows) - 1u) / std::max(1u, c.sliceRows);
                const VkDeviceSize pairedBytes =
                    VkDeviceSize(pairedSlotWords(c)) * 4u * (pairedSlices + 1u);
                cabacBytes = std::max(idrBytes, pairedBytes);
            }
            createBuffer(CabacBytes, cabacBytes, storage, deviceMemory);
        }
        if (readRecon) createBuffer(ReadRecon, frameBytes, transferDst, hostMemory);
        std::memset(buffers[Upload].mapped, 0, static_cast<std::size_t>(sourceSize));
        std::memset(buffers[Rate].mapped, 0, 9 * sizeof(std::int32_t));
        std::memcpy(buffers[Tables].mapped, cavlcCodes, sizeof(cavlcCodes));

        std::array<VkDescriptorSetLayoutBinding, bindings> layout{};
        for (std::uint32_t i = 0; i < bindings; ++i)
            layout[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        auto layoutInfo = info<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        layoutInfo.bindingCount = bindings;
        layoutInfo.pBindings = layout.data();
        check(vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &setLayout), "vkCreateDescriptorSetLayout");
        VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(FrameConfig)};
        auto pipeLayout = info<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        pipeLayout.setLayoutCount = 1;
        pipeLayout.pSetLayouts = &setLayout;
        pipeLayout.pushConstantRangeCount = 1;
        pipeLayout.pPushConstantRanges = &push;
        check(vkCreatePipelineLayout(device, &pipeLayout, nullptr, &pipelineLayout), "vkCreatePipelineLayout");
        std::uint32_t slotCount = c.references + 2; // anchors + B scratch
        referenceSlots = c.references + 1;          // anchor ring only
        std::uint32_t setTotal = slotCount;
#ifdef WX_RING
        // Descriptor sets are indexed ringIndex * referenceSlots + slot in
        // encode() and decomposed the same way in updateDescriptors(), so
        // the ring stride must be referenceSlots. Using slotCount here
        // allocated 3 extra sets whose decomposition reads ringSources /
        // ringOutputs out of bounds (ri == ringSlots) and feeds heap
        // garbage to vkUpdateDescriptorSets -- intermittent driver AV.
        // (B scratch sets are only used with the ring off.)
        if (ringActive) setTotal = referenceSlots * ringSlots;
#endif
        VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, setTotal * bindings};
        auto poolInfo = info<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        poolInfo.maxSets = setTotal;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &poolSize;
        check(vkCreateDescriptorPool(device, &poolInfo, nullptr, &descriptorPool), "vkCreateDescriptorPool");
        std::vector<VkDescriptorSetLayout> layouts(setTotal, setLayout);
        sets.resize(setTotal);
        auto setInfo = info<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        setInfo.descriptorPool = descriptorPool;
        setInfo.descriptorSetCount = setTotal;
        setInfo.pSetLayouts = layouts.data();
        check(vkAllocateDescriptorSets(device, &setInfo, sets.data()), "vkAllocateDescriptorSets");
        RT("init: descriptors begin");
        for (std::uint32_t i = 0; i < setTotal; ++i) updateDescriptors(i);
        RT("init: descriptors done");
        for (int i = 0; i < StageCount; ++i) {
            if ((i == FlatIntra && !c.flatIntra) || (i == Deblock && c.deblock != 1)) continue;
            pipelines[i] = makePipeline(shaderNames[i]);
        }
        if (c.deblock == 2) frameDeblock = makePipeline("deblock_frame");
        // CABAC slice-entropy pipeline: created only for CABAC-configured
        // encoders (aq bit 20) or the VK264_CABAC_PIPELINE env override;
        // creating it unconditionally cost a shader load + pipeline compile
        // on every EncoderGpu construction (three per two-pass run).
        if ((c.aq & (1u << 20)) != 0u || envFlag("VK264_CABAC_PIPELINE")) cabac = makePipeline("cabac");
        if (parallelCapable) {
            sliceOffsets = makePipeline("slice_offsets");
            sliceBodies = makePipeline("slice_bodies");
            // Parity byte-repack (shaders/repack.comp): removes inter-slot
            // word padding so the stream matches x264 byte-for-byte.
            if ((c.aq & (1u << 22)) != 0u) repack = makePipeline("repack");
            if ((c.aq & (1u << 22)) != 0u) {
                parityCounts = makePipeline("parity_counts");
                parityWave = makePipeline("parity_wave");
            }
            for (int i = 0; i < 3; ++i) {
                auto name = "slice_epb" + std::to_string(i);
                sliceEpb[i] = makePipeline(name.c_str());
            }
        }

        RT("init: pipelines done");
        auto commandPoolInfo = info<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        commandPoolInfo.queueFamilyIndex = queueFamily;
#ifdef WX_RING
        if (ringActive) commandPoolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
#endif
        check(vkCreateCommandPool(device, &commandPoolInfo, nullptr, &commandPool), "vkCreateCommandPool");
        auto commandInfo = info<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        commandInfo.commandPool = commandPool;
        commandInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
#ifdef WX_RING
        commandInfo.commandBufferCount = ringActive ? ringSlots : 1;
        ringCommands.resize(commandInfo.commandBufferCount);
        check(vkAllocateCommandBuffers(device, &commandInfo, ringCommands.data()), "vkAllocateCommandBuffers");
        commands = ringCommands[0];
#else
        commandInfo.commandBufferCount = 1;
        check(vkAllocateCommandBuffers(device, &commandInfo, &commands), "vkAllocateCommandBuffers");
#endif
        auto fenceInfo = info<VkFenceCreateInfo>(VK_STRUCTURE_TYPE_FENCE_CREATE_INFO);
#ifdef WX_RING
        if (ringActive) {
            fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            ringFences.resize(ringSlots);
            for (auto& f : ringFences) check(vkCreateFence(device, &fenceInfo, nullptr, &f), "vkCreateFence");
            fence = ringFences[0];
        } else
#endif
        {
            check(vkCreateFence(device, &fenceInfo, nullptr, &fence), "vkCreateFence");
        }
        if (timestampBits && timestampsEnabled) {
            auto queryInfo = info<VkQueryPoolCreateInfo>(VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO);
            queryInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
            queryInfo.queryCount = StageCount + 1;
            check(vkCreateQueryPool(device, &queryInfo, nullptr, &timestamps), "vkCreateQueryPool");
        }
        RT("init: done");
    }

    void updateDescriptors(unsigned index) {
        const Resource order[] = {Source, Recon, Recon, Coefficients, Slices, Records, Output, Rate, Tables,
                                  Vectors, Filtered, QuarterLuma, Syntax, Bodies, BAux, CabacStates, CabacBytes};
#ifdef WX_RING
        const unsigned slots = referenceSlots;
        const unsigned slot = ringActive ? index % slots : index;
        const unsigned ri = ringActive ? index / slots : 0;
#else
        const unsigned slot = index;
        const unsigned ri = 0;
#endif
        std::array<VkDescriptorBufferInfo, bindings> desc{};
        std::array<VkWriteDescriptorSet, bindings> writes{};
        for (std::uint32_t i = 0; i < bindings; ++i) {
            Resource resource = order[i];
#ifdef WX_RING
            if (ringActive && resource == Source) {
                const auto& b = ringSources[ri];
                desc[i] = {b.handle, 0, b.size};
            } else if (ringActive && resource == Output) {
                const auto& b = ringOutputs[ri];
                desc[i] = {b.handle, 0, b.size};
            } else {
                const auto& b = buffers[resource];
                desc[i] = {b.handle, 0, b.size};
            }
#else
            const auto& b = buffers[resource];
            desc[i] = {b.handle, 0, b.size};
#endif
            if (i == 2) desc[i] = {buffers[Recon].handle, referenceStride * slot, frameBytes};
            writes[i] = info<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
            writes[i].dstSet = sets[index];
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &desc[i];
        }
        vkUpdateDescriptorSets(device, bindings, writes.data(), 0, nullptr);
    }

    void copy(Resource from, Resource to, VkDeviceSize sourceOffset = 0) {
        VkBufferCopy region{sourceOffset, 0, buffers[to].size};
        vkCmdCopyBuffer(commands, buffers[from].handle, buffers[to].handle, 1, &region);
    }

    void barrier(VkPipelineStageFlags before, VkAccessFlags src, VkPipelineStageFlags after, VkAccessFlags dst) {
        auto m = info<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
        m.srcAccessMask = src;
        m.dstAccessMask = dst;
        vkCmdPipelineBarrier(commands, before, after, 0, 1, &m, 0, nullptr, 0, nullptr);
    }

    // Parity wavefronts exchange only this wave's matches[] (Vectors) between
    // consecutive Motion/Residual dispatches.  A global VkMemoryBarrier at
    // every one of the ~316 wave boundaries costs ~90% of frame time; a
    // buffer barrier scoped to the MB slots written by this wave carries the
    // same R2 visibility guarantee (earlier waves' barriers already published
    // their own slots, and a full barrier closes the wave loop).
    void vectorBarrier(const FrameConfig& c, std::uint32_t wave, std::uint32_t yMin, std::uint32_t yMax,
                       VkPipelineStageFlags before, VkAccessFlags src,
                       VkPipelineStageFlags after, VkAccessFlags dst) {
        constexpr std::uint64_t matchBytes = 9u * 16u; // MATCH_STRIDE(9) * sizeof(MotionMatch)
        std::uint32_t firstMb = yMin * c.mbWidth + (wave - 2u * yMin);
        std::uint32_t lastMb = yMax * c.mbWidth + (wave - 2u * yMax);
        auto m = info<VkBufferMemoryBarrier>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER);
        m.srcAccessMask = src;
        m.dstAccessMask = dst;
        m.buffer = buffers[Vectors].handle;
        m.offset = VkDeviceSize(firstMb) * matchBytes;
        m.size = VkDeviceSize(lastMb - firstMb + 1u) * matchBytes;
        // Pass-0 compact intra flags in BAux are written by each wave and
        // scanned by later waves; publish them in the same barrier.
        auto mb = info<VkBufferMemoryBarrier>(VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER);
        mb.srcAccessMask = src;
        mb.dstAccessMask = dst;
        mb.buffer = buffers[BAux].handle;
        mb.offset = VkDeviceSize(16u + c.mbWidth * c.mbHeight) * sizeof(std::uint32_t);
        mb.size = VkDeviceSize(c.mbWidth * c.mbHeight) * sizeof(std::uint32_t);
        VkBufferMemoryBarrier bars[2]{m, mb};
        vkCmdPipelineBarrier(commands, before, after, 0, 0, nullptr, 2, bars, 0, nullptr);
    }

    void dispatch(Stage stage, std::uint32_t groups, std::uint32_t rows = 1, bool stamp = true) {
        if (groups) {
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[stage]);
            vkCmdDispatch(commands, groups, rows, 1);
        }
        if (timestamps && stamp) vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, stage + 1);
    }

    void dispatchPipeline(VkPipeline pipeline, std::uint32_t groups, std::uint32_t rows = 1) {
        if (groups) {
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            vkCmdDispatch(commands, groups, rows, 1);
        }
    }

    void dispatchDeblock(const FrameConfig& c) {
        if (c.deblock != 2) {
            dispatch(Deblock, c.deblock ? c.sliceCount : 0);
            return;
        }
        const auto tilesU = (c.mbWidth + c.mbHeight + 6) / 8;
        const auto tilesV = (c.mbHeight + 7) / 8;
        const auto maxDelta = (c.mbWidth + 6) / 8;
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, frameDeblock);
        for (std::uint32_t wave = 0; wave < tilesU + tilesV - 1; ++wave) {
            // A tile covers u=4*tileU+[0,3] and y=4*tileV+[0,3].
            // Its possible x values straddle 4*(tileU-tileV).
            auto first = std::max(wave >= tilesU ? wave - tilesU + 1 : 0,
                                  wave > maxDelta ? (wave - maxDelta + 1) / 2 : 0);
            auto last = std::min(tilesV - 1, wave / 2);
            if (first > last) continue;
            vkCmdPushConstants(commands, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
                               offsetof(FrameConfig, deblockWave), sizeof(wave), &wave);
            vkCmdDispatch(commands, last - first + 1, 1, 1);
            if (wave < tilesU + tilesV - 2)
                barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
        }
        if (timestamps) vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, Deblock + 1);
    }

#ifdef WX_RING
    // Must be called before the host writes into the frame's Upload buffer:
    // the wait retires the submission that previously owned this ring slot.
    void beginFrame(std::uint32_t frameIndex) {
        if (!ringActive) return;
        ringIndex = frameIndex % ringSlots;
        auto& slotFence = ringFences[ringIndex];
        if (frameIndex >= ringSlots) {
            check(vkWaitForFences(device, 1, &slotFence, VK_TRUE,
                                  std::numeric_limits<std::uint64_t>::max()), "ring vkWaitForFences");
            auto* previous = static_cast<const std::uint32_t*>(ringOutputs[ringIndex].mapped);
            if (previous[1] || previous[0] > ringOutputs[ringIndex].size - 16)
                throw std::runtime_error("Slice syntax or capacity error at ring frame " + std::to_string(frameIndex - ringSlots));
            deferredCopy.resize(16 + previous[0]);
            std::memcpy(deferredCopy.data(), previous, deferredCopy.size());
            auto* out = reinterpret_cast<const std::uint32_t*>(deferredCopy.data());
            deferred = EncodedFrame{deferredCopy.data() + 16, out[0],
                                    out[2] & 255u, out[3] & 65535u, out[2] >> 8u, out[3] >> 16u, nullptr, {}};
            haveDeferred = true;
        } else {
            deferred = EncodedFrame{};
            deferred.annexB = static_cast<const char*>(ringOutputs[ringIndex].mapped);
            haveDeferred = false;
        }
        commands = ringCommands[ringIndex];
        fence = slotFence;
        buffers[Upload] = ringUploads[ringIndex];
        buffers[Source] = ringSources[ringIndex];
        buffers[Output] = ringOutputs[ringIndex];
    }
#endif

    // SHADER-ABI: a whole-frame IDR slice keeps intra prediction legal, but
    // one workgroup would serially walk 8160 MBs at 1080p (~60 ms).  Diagonal
    // waves (w=2y+x) are independent because every MB depends on its left,
    // above, topleft and topright neighbours, all in earlier waves.  Barriers
    // between waves reproduce raster-order reconstruction byte for byte.
    void dispatchIdrWaves(const FrameConfig& c) {
        constexpr auto compute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        constexpr auto write = VK_ACCESS_SHADER_WRITE_BIT;
        constexpr auto read = VK_ACCESS_SHADER_READ_BIT;
        vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[Residual]);
        std::uint32_t waves = c.mbWidth + 2u * (c.mbHeight - 1u);
        for (std::uint32_t wave = 0u; wave < waves; ++wave) {
            std::uint32_t yMin = wave < c.mbWidth ? 0u : (wave - c.mbWidth + 2u) / 2u;
            std::uint32_t yMax = std::min(c.mbHeight - 1u, wave / 2u);
            vkCmdPushConstants(commands, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
                               offsetof(FrameConfig, idrWave), sizeof(wave), &wave);
            vkCmdDispatch(commands, yMax - yMin + 1u, 1, 1);
            if (wave + 1u < waves) barrier(compute, write, compute, read | write);
        }
        if (timestamps) vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, Residual + 1);
    }

    // Parity P frames: x264's raster-causal analyse/encode order means an
    // MB's dia search and probe/intra decisions read neighbours' FINAL
    // MVs/types. The fused parity_wave shader runs Motion then Residual in
    // one workgroup per MB, so each wave needs one pipeline barrier instead
    // of two. Wavefront w = 2*y + x (skewed): left/top/topleft are
    // in waves w-1/w-2/w-3 and topright (x+1,y-1) in wave w-1, so every
    // neighbour is final before the MB runs (plain x+y diagonals would
    // put topright in the same wave).
    void dispatchParityPWaves(const FrameConfig& c, bool secondPass) {
        constexpr auto compute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        constexpr auto write = VK_ACCESS_SHADER_WRITE_BIT;
        constexpr auto read = VK_ACCESS_SHADER_READ_BIT;
        if (secondPass) {
            // Re-push the full config (aq bit 23 set by the caller: use the
            // exact raster intra prefix counts from parity_counts).
            vkCmdPushConstants(commands, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
        }
        std::uint32_t waves = c.mbWidth + 2u * (c.mbHeight - 1u);
        for (std::uint32_t wave = 0u; wave < waves; ++wave) {
            std::uint32_t yMin = wave < c.mbWidth ? 0u : (wave - c.mbWidth + 2u) / 2u;
            std::uint32_t yMax = std::min(c.mbHeight - 1u, wave / 2u);
            std::uint32_t count = yMax - yMin + 1u;
            vkCmdPushConstants(commands, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT,
                               offsetof(FrameConfig, idrWave), sizeof(wave), &wave);
            vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, parityWave);
            vkCmdDispatch(commands, count, 1, 1);
            vectorBarrier(c, wave, yMin, yMax, compute, write, compute, read | write);
        }
    }

    EncodedFrame encode(FrameConfig c, const PictureInfo& pic = {}) {
        RT("encode: enter");
        constexpr auto compute = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        constexpr auto transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr auto write = VK_ACCESS_SHADER_WRITE_BIT;
        constexpr auto read = VK_ACCESS_SHADER_READ_BIT;
        bool isB = pic.b;
        if (isB) {
            c.aq |= 1u << 17;
            // B pictures use the paired 4-row slice layout; FrameConfig still
            // carries one slice per MB row, which makes entropy write headers
            // for slices with no macroblocks.
            c.sliceCount = (c.mbHeight + c.sliceRows - 1u) / c.sliceRows;
            c.slotWords = pairedSlotWords(c);
        } else c.aq &= ~(1u << 17);
        // B streams keep a single IDR at frame 0.  Further GOP boundaries are
        // ordinary P anchors: repeated IDRs reset FFmpeg's frame_num/POC state
        // while the B reference schedule assumes a continuous decode order.
        bool bEnabled = (c.aq & (1u << 19)) != 0u;
        bool intra = !isB && (bEnabled ? c.frameIndex == 0u
                                       : c.frameIndex % c.gop == 0u);
        bool paired = !intra && !isB && c.sliceRows >= 2 && c.partitions == 0;
        bool parity = (c.aq & (1u << 22)) != 0u;
        // Parity: x264 ultrafast writes one slice per picture; collapse the
        // P slice layout to the whole frame (buffer reservations for the
        // whole-frame slot already exist for parity IDR).
        if (parity && !isB) c.sliceRows = c.mbHeight;
        bool parallelSlices = parallelCapable && (paired || isB || (intra && c.gop > 1u) || (parity && intra));
        // SHADER-ABI: see layout.glsl::idrWholeFrame().  One whole-frame slice
        // keeps intra prediction within the slice boundary (H.264 8.3.1).
        // Parity mode: IDR is one whole-frame slice even in CABAC mode
        // (x264 sliced_threads=0 equivalent), regardless of GOP length.
        const bool cabacSlices = (c.aq & (1u << 20)) != 0u && c.sliceRows >= 2u && c.partitions == 0u && !(parity && intra);
        if (intra && (c.gop > 1u || parity) && !cabacSlices) {
            c.sliceCount = 1u;
            c.slotWords = idrSlotWords(c);
        }
        if (paired || (intra && cabacSlices)) {
            c.slotWords = pairedSlotWords(c);
            c.sliceCount = (c.mbHeight + c.sliceRows - 1) / c.sliceRows;
        }
#ifdef WX_RING
        if (ringActive) RT("encode: ring selected");
#endif
        WX_PROF_START(reset);
#ifdef WX_RING
        if (ringActive) check(vkResetCommandBuffer(commands, 0), "vkResetCommandBuffer");
        else
#endif
        check(vkResetCommandPool(device, commandPool, 0), "vkResetCommandPool");
        check(vkResetFences(device, 1, &fence), "vkResetFences");
        WX_PROF_ADD(reset);
        WX_PROF_START(record);
        auto begin = info<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(commands, &begin), "vkBeginCommandBuffer");
        barrier(compute | transfer, write | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                compute | transfer, read | write | VK_ACCESS_TRANSFER_WRITE_BIT);
        // The parallel assembly uses atomic word ORs into the Slices buffer;
        // clear all regions (final NAL, raw RBSP, summaries, metadata, offsets).
        if (parallelCapable) vkCmdFillBuffer(commands, buffers[Slices].handle, 0, VK_WHOLE_SIZE, 0);
        copy(Upload, Source);
        if (c.frameIndex == 0) vkCmdFillBuffer(commands, buffers[Rate].handle, 0, VK_WHOLE_SIZE, 0);
        barrier(transfer, VK_ACCESS_TRANSFER_WRITE_BIT, compute, read | write);
        if (timestamps) {
            vkCmdResetQueryPool(commands, timestamps, 0, StageCount + 1);
            vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, 0);
        }
        auto slotCount = c.references + 2; // last slot is the B scratch slot
        auto slot = isB ? slotCount - 1u : (anchorCounter++ % (c.references + 1u));
        auto previousSlot = isB ? pic.list0Slot
                                : (slot + c.references) % (c.references + 1u);
        c.referenceStrideWords = static_cast<std::uint32_t>(referenceStride / 4);
        c.previousWords = previousSlot * c.referenceStrideWords;
        // BAux config: [0]=isB, [1]=list0 words, [2]=list1 words,
        // [3]=frame_num, [4]=poc_lsb, [5]=col slot, [6]=dist scale.
        std::array<std::uint32_t, 16> aux{};
        aux[0] = isB ? 1u : 0u;
        aux[1] = pic.list0Slot * c.referenceStrideWords;
        aux[2] = pic.list1Slot * c.referenceStrideWords;
        aux[3] = pic.frameNum;
        aux[4] = pic.pocLsb;
        aux[5] = pic.colSlot;
        aux[6] = 128u;
        vkCmdUpdateBuffer(commands, buffers[BAux].handle, 0, sizeof(aux), aux.data());
        if (parity && !intra && !isB)
            vkCmdFillBuffer(commands, buffers[BAux].handle,
                            VkDeviceSize(16u + c.mbWidth * c.mbHeight) * sizeof(std::uint32_t),
                            VkDeviceSize(c.mbWidth * c.mbHeight) * sizeof(std::uint32_t), 0u);
        barrier(transfer, VK_ACCESS_TRANSFER_WRITE_BIT, compute, read | write);
#ifdef WX_RING
        auto setIndex = ringActive ? ringIndex * referenceSlots + slot : slot;
#else
        auto setIndex = slot;
#endif
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &sets[setIndex], 0, nullptr);
        vkCmdPushConstants(commands, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
        auto mbCount = c.mbWidth * c.mbHeight;
        bool pyramid = !intra && !isB && c.motionRadius >= 4;
        dispatch(Pyramid, pyramid ? (c.mbWidth + 3) / 4 : 0, (c.mbHeight + 1) / 2);
        bool filter = !intra && !isB && ((c.subpel && c.motionRadius) || (parity && ((c.aq >> 26) & 15u) >= 1u));
        dispatch(HalfPel, filter ? c.mbWidth + 1 : 0, 2 * c.mbHeight + 1);
        if (filter || pyramid) barrier(compute, write, compute, read);
        bool parityP = parity && !intra && !isB;
        if (parityP) {
            dispatchParityPWaves(c, false);
            // Exact raster intra-prefix counts for the fast-intra gate need
            // final types of raster-previous MBs, some in later waves: run
            // the counts kernel after pass 1 and re-run the waves once with
            // the exact counts (aq bit 23). One extra pass was verified to
            // reproduce every byte-exact parity fixture (ultrafast/superfast
            // CAVLC+CABAC, veryfast CAVLC+CABAC IDR, QP22/38). parity_counts
            // sets BAux[15] so the extra wave pass early-outs in the shaders
            // when no fast-intra gate changed.
            for (int pass = 0; pass < 1 && parityCounts != VK_NULL_HANDLE; ++pass) {
                vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_COMPUTE, parityCounts);
                vkCmdDispatch(commands, 1, 1, 1);
                // parity_counts writes the exact raster intra-prefix counts plus
                // the gateChanged predicate in BAux[15].  Conditional rendering
                // discards the whole second wave pass on the GPU when no
                // fast-intra gate changed, without any host sync (which caused
                // device loss with an adaptive two-submit design).  On devices
                // without the extension, the shaders still early-out on
                // bWords[15].
                barrier(compute, write,
                        compute | (conditionalRendering ? VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT : 0u),
                        read | write | (conditionalRendering ? VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT : 0u));
                FrameConfig c2 = c;
                c2.aq |= (1u << 23);
                if (conditionalRendering) {
                    auto cond = info<VkConditionalRenderingBeginInfoEXT>(VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT);
                    cond.buffer = buffers[BAux].handle;
                    cond.offset = 15u * sizeof(std::uint32_t);
                    beginConditionalRendering(commands, &cond);
                }
                dispatchParityPWaves(c2, true);
                if (conditionalRendering) endConditionalRendering(commands);
            }
            // Parity P waves bypass dispatch(), so stamp their combined
            // Motion/Residual/counts/second-pass interval here. Unused
            // spatial/older_references/residual slots get the same stamp to
            // report zero rather than stale IDR values.
            if (timestamps)
                for (int s = Motion + 1; s <= Residual + 1; ++s)
                    vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, s);
        }
        else {
        dispatch(Motion, intra || isB ? 0 : mbCount, c.partitions && c.motionRadius ? 9 : 1);
        barrier(compute, write, compute, read | write);
        bool spatial = pyramid && c.partitions == 0 && c.subpel;
        dispatch(Spatial, spatial ? mbCount : 0);
        if (spatial) barrier(compute, write, compute, read | write);
        bool olderReferences = paired && !isB && c.references > 1 && c.frameIndex % c.gop > 1;
        dispatch(OlderReferences, olderReferences ? mbCount : 0);
        if (olderReferences) barrier(compute, write, compute, read | write);
        // Residual walks each slice serially inside one workgroup when
        // neighbouring macroblocks can affect each other (intra prediction,
        // CAVLC nC context, and the motion predictor).  One workgroup per
        // slice keeps slices parallel while removing cross-workgroup races;
        // the shader emits a buffer memory barrier between consecutive MBs.
        if (intra && (c.gop > 1u || parity) && !cabacSlices) dispatchIdrWaves(c);
        else dispatch(Residual, c.sliceCount);
        }
        barrier(compute, write, compute, read | write);
        bool flatIntra = paired && c.flatIntra && !parity; // parity: x264 has no flat-intra conversion stage
        dispatch(FlatIntra, flatIntra ? c.sliceCount : 0);
        if (flatIntra) barrier(compute, write, compute, read | write);
        bool mbFlags = paired || isB;
        dispatch(MbFlags, mbFlags ? c.sliceCount : 0);
        if (mbFlags) barrier(compute, write, compute, read | write);
        dispatchDeblock(c);
        const bool cabacMode = (c.aq & (1u << 20)) != 0u;
        dispatch(MbEntropy, (parallelSlices && !cabacMode) ? (mbCount + 31) / 32 : 0);
        if (parallelSlices && !cabacMode) barrier(compute, write, compute, read | write);
        // All parallel sub-passes are timed as part of the Entropy stage.
        dispatch(Entropy, (c.sliceCount + 8) / 8, 1, false);
        barrier(compute, write, compute, read | write);
        if (parallelSlices) {
            std::uint32_t chunkGroups = (parallelSummaryWords(c.slotWords) + 63) / 64;
            if (cabacMode) {
                dispatchPipeline(cabac, c.sliceCount + 1);
                barrier(compute, write, compute, read | write);
            } else {
                dispatchPipeline(sliceOffsets, c.sliceCount + 1);
                barrier(compute, write, compute, read | write);
                dispatchPipeline(sliceBodies, (mbCount + 63) / 64);
                barrier(compute, write, compute, read | write);
            }
            dispatchPipeline(sliceEpb[0], chunkGroups, c.sliceCount + 1);
            barrier(compute, write, compute, read | write);
            dispatchPipeline(sliceEpb[1], 1, c.sliceCount + 1);
            barrier(compute, write, compute, read | write);
            dispatchPipeline(sliceEpb[2], chunkGroups, c.sliceCount + 1);
            barrier(compute, write, compute, read | write);
        }
        if (timestamps) vkCmdWriteTimestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timestamps, Entropy + 1);
        dispatch(Scan, 1);
        barrier(compute, write, compute, read | write);
        dispatch(Assemble, c.sliceCount + 1);
        if (parity && parallelSlices && repack != VK_NULL_HANDLE) {
            barrier(compute, write, compute, read | write);
            dispatchPipeline(repack, 1, 1);
            barrier(compute, write, compute, read | write);
        }
        if (buffers[ReadRecon].mapped) {
            barrier(compute, write, transfer, VK_ACCESS_TRANSFER_READ_BIT);
            copy(Recon, ReadRecon, slot * referenceStride);
        }
        if (parityP) {
            // Parity: snapshot this frame's mvr mirror (seed region) as the
            // previous frame's temporal-candidate source for the next frame.
            barrier(compute, write, transfer, VK_ACCESS_TRANSFER_READ_BIT);
            VkBufferCopy region{VkDeviceSize(9) * mbCount * 16, VkDeviceSize(10) * mbCount * 16,
                                VkDeviceSize(mbCount) * 16};
            vkCmdCopyBuffer(commands, buffers[Vectors].handle, buffers[Vectors].handle, 1, &region);
            barrier(transfer, VK_ACCESS_TRANSFER_WRITE_BIT, compute, VK_ACCESS_SHADER_READ_BIT);
        }
        barrier(compute | transfer, write | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
        check(vkEndCommandBuffer(commands), "vkEndCommandBuffer");
        RT("encode: recorded");
        WX_PROF_ADD(record);
        WX_PROF_START(submit);
        auto submit = info<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commands;
        check(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit");
        RT("encode: submitted");
        WX_PROF_ADD(submit);
        WX_PROF_START(wait);
#ifdef WX_RING
        if (ringActive) {
            // The current submission is still in flight; its output is read
            // when this ring slot is reused (or during drain).
            WX_PROF_INC_FRAMES();
            (void)haveDeferred;
            return deferred;
        }
#endif
        check(vkWaitForFences(device, 1, &fence, VK_TRUE, std::numeric_limits<std::uint64_t>::max()), "vkWaitForFences");
        WX_PROF_ADD(wait);

        WX_PROF_START(outParse);
        auto* output = static_cast<const std::uint32_t*>(buffers[Output].mapped);
        if (output[1] || output[0] > buffers[Output].size - 16)
            throw std::runtime_error("Slice syntax or capacity error at frame " + std::to_string(c.frameIndex));
        EncodedFrame result{reinterpret_cast<const char*>(output + 4), output[0], output[2] & 255u,
                            output[3] & 65535u, output[2] >> 8u, output[3] >> 16u,
                            static_cast<const char*>(buffers[ReadRecon].mapped), {}};
        if ((c.aq & (1u << 22)) != 0u) {
            // Parity: scan reports word-granular length; x264 streams end at
            // the last RBSP byte. Trailing zero bytes are never RBSP content
            // (the stop bit is set in the final byte), so trim them.
            while (result.bytes > 0 && result.annexB[result.bytes - 1] == 0) --result.bytes;
        }
        WX_PROF_ADD(outParse);
        WX_PROF_START(query);
        if (timestamps) {
            std::array<std::uint64_t, StageCount + 1> ticks{};
            // The fence above already guarantees the submitted timestamp writes
            // have completed.  WAIT_BIT can hang on some drivers when a stage's
            // query was never written (e.g. skipped dispatch), so poll without
            // WAIT_BIT and only report when all queries are available.
            VkResult qr = vkGetQueryPoolResults(device, timestamps, 0, StageCount + 1,
                                                sizeof(ticks), ticks.data(), sizeof(ticks[0]),
                                                VK_QUERY_RESULT_64_BIT);
            if (qr == VK_SUCCESS) {
                auto mask = timestampBits == 64 ? ~std::uint64_t(0) : (std::uint64_t(1) << timestampBits) - 1;
                for (int i = 0; i < StageCount; ++i)
                    result.gpuMilliseconds[i] = double((ticks[i + 1] - ticks[i]) & mask) * properties.limits.timestampPeriod / 1e6;
            }
        }
        WX_PROF_ADD(query);
        WX_PROF_INC_FRAMES();
        return result;
    }

#ifdef WX_RING
    std::vector<EncodedFrame> drainAllImpl(std::uint32_t frameCount) {
        std::vector<EncodedFrame> result;
        if (!ringActive) return result;
        // Only slots that were actually submitted hold output.  Draining all
        // ringSlots for a clip shorter than the ring reads uninitialised slots
        // and makes the caller record frames at negative (unsigned-wrapped)
        // indices.
        const unsigned count = std::min<unsigned>(ringSlots, frameCount);
        result.reserve(count);
        for (unsigned k = 0; k < count; ++k) {
            const std::uint32_t index = frameCount - count + k;
            const unsigned ri = index % ringSlots;
            check(vkWaitForFences(device, 1, &ringFences[ri], VK_TRUE,
                                  std::numeric_limits<std::uint64_t>::max()), "drain vkWaitForFences");
            auto* out = static_cast<const std::uint32_t*>(ringOutputs[ri].mapped);
            if (out[1] || out[0] > ringOutputs[ri].size - 16)
                throw std::runtime_error("Slice syntax or capacity error at drained frame " + std::to_string(index));
            result.push_back(EncodedFrame{reinterpret_cast<const char*>(out + 4), out[0],
                                          out[2] & 255u, out[3] & 65535u, out[2] >> 8u, out[3] >> 16u,
                                          nullptr, {}});
        }
        return result;
    }
#endif
};

EncoderGpu::EncoderGpu(const FrameConfig& c, bool readRecon, std::filesystem::path shaderDirectory, bool timestamps)
    : impl_(std::make_unique<Impl>()) {
    impl_->shaderDirectory = shaderDirectory.empty() ? std::filesystem::path(WX_SHADER_DIR)
                                                      : std::move(shaderDirectory);
    impl_->init(c, readRecon, timestamps);
}
EncoderGpu::~EncoderGpu() = default;
char* EncoderGpu::input() { return static_cast<char*>(impl_->buffers[Impl::Upload].mapped); }
char* EncoderGpu::input(std::uint32_t frameIndex) {
#ifdef WX_RING
    if (impl_->ringActive)
        return static_cast<char*>(impl_->ringUploads[frameIndex % Impl::ringSlots].mapped);
#endif
    return input();
}
void EncoderGpu::beginFrame(std::uint32_t frameIndex) {
#ifdef WX_RING
    impl_->beginFrame(frameIndex);
#else
    (void)frameIndex;
#endif
}
EncodedFrame EncoderGpu::encode(const FrameConfig& c) { return impl_->encode(c); }
EncodedFrame EncoderGpu::encode(const FrameConfig& c, const PictureInfo& info) { return impl_->encode(c, info); }
std::string EncoderGpu::deviceName() const { return impl_->properties.deviceName; }
#ifdef WX_RING
bool EncoderGpu::ringEnabled() const { return impl_->ringActive; }
unsigned EncoderGpu::ringDepth() const { return Impl::ringSlots; }
std::vector<EncodedFrame> EncoderGpu::drainAll(std::uint32_t frameCount) { return impl_->drainAllImpl(frameCount); }
#endif

// Byte-exact parity harness: minimal Vulkan compute dispatch shared by all
// byteexact/<unit>/ parity drivers.
//
// Contract for unit shaders:
//   - bindings 0..7 are storage buffers; binding k is buffers[k] (uint32
//     words, in/out). Unused trailing bindings point at a dummy buffer.
//   - push constants are uint32 words at offset 0 (declare the exact struct
//     in GLSL; sizes up to 256 bytes are covered by the pipeline layout).
//   - entry point is always "main".
//
// This header is the ONLY shared file unit drivers depend on. It is frozen
// for the porting campaign: units must not need changes here. If a unit
// genuinely needs a new capability, note it in that unit's README for the
// integrator instead of editing this file.

#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace byteexact {

inline void checkVk(VkResult r, const char* what) {
    if (r != VK_SUCCESS)
        throw std::runtime_error(std::string(what) + " failed with VkResult " +
                                 std::to_string(r));
}

class Gpu {
public:
    static constexpr std::uint32_t kMaxBindings = 8;
    static constexpr std::uint32_t kMaxPushBytes = 256;

    Gpu() {
        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.apiVersion = VK_API_VERSION_1_1;
        VkInstanceCreateInfo inst{};
        inst.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        inst.pApplicationInfo = &app;
        checkVk(vkCreateInstance(&inst, nullptr, &instance_), "vkCreateInstance");

        std::uint32_t count = 0;
        checkVk(vkEnumeratePhysicalDevices(instance_, &count, nullptr), "enumerate");
        std::vector<VkPhysicalDevice> devices(count);
        checkVk(vkEnumeratePhysicalDevices(instance_, &count, devices.data()), "enumerate");

        int bestScore = -1;
        for (VkPhysicalDevice dev : devices) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties(dev, &props);
            if (props.apiVersion < VK_API_VERSION_1_1) continue;
            std::uint32_t families = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(dev, &families, nullptr);
            std::vector<VkQueueFamilyProperties> queues(families);
            vkGetPhysicalDeviceQueueFamilyProperties(dev, &families, queues.data());
            for (std::uint32_t f = 0; f < families; ++f) {
                if (!(queues[f].queueFlags & VK_QUEUE_COMPUTE_BIT) || !queues[f].queueCount)
                    continue;
                int score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2 : 1;
                if (score > bestScore) {
                    bestScore = score;
                    physical_ = dev;
                    family_ = f;
                    vkGetPhysicalDeviceMemoryProperties(dev, &memoryProps_);
                }
            }
        }
        if (!physical_) throw std::runtime_error("No Vulkan 1.1 compute device");

        float priority = 1.0f;
        VkDeviceQueueCreateInfo queueInfo{};
        queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queueInfo.queueFamilyIndex = family_;
        queueInfo.queueCount = 1;
        queueInfo.pQueuePriorities = &priority;
        VkDeviceCreateInfo devInfo{};
        devInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        devInfo.queueCreateInfoCount = 1;
        devInfo.pQueueCreateInfos = &queueInfo;
        checkVk(vkCreateDevice(physical_, &devInfo, nullptr, &device_), "vkCreateDevice");
        vkGetDeviceQueue(device_, family_, 0, &queue_);

        std::array<VkDescriptorSetLayoutBinding, kMaxBindings> bindings{};
        for (std::uint32_t i = 0; i < kMaxBindings; ++i) {
            bindings[i] = {};
            bindings[i].binding = i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        }
        VkDescriptorSetLayoutCreateInfo layoutInfo{};
        layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        layoutInfo.bindingCount = kMaxBindings;
        layoutInfo.pBindings = bindings.data();
        checkVk(vkCreateDescriptorSetLayout(device_, &layoutInfo, nullptr, &layout_),
                "descriptor layout");

        VkPushConstantRange push{};
        push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        push.offset = 0;
        push.size = kMaxPushBytes;
        VkPipelineLayoutCreateInfo pipeLayout{};
        pipeLayout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipeLayout.setLayoutCount = 1;
        pipeLayout.pSetLayouts = &layout_;
        pipeLayout.pushConstantRangeCount = 1;
        pipeLayout.pPushConstantRanges = &push;
        checkVk(vkCreatePipelineLayout(device_, &pipeLayout, nullptr, &pipelineLayout_),
                "pipeline layout");

        VkDescriptorPoolSize pool{};
        pool.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        pool.descriptorCount = kMaxBindings;
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.maxSets = 1;
        poolInfo.poolSizeCount = 1;
        poolInfo.pPoolSizes = &pool;
        checkVk(vkCreateDescriptorPool(device_, &poolInfo, nullptr, &descriptorPool_),
                "descriptor pool");
        VkDescriptorSetAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        alloc.descriptorPool = descriptorPool_;
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &layout_;
        checkVk(vkAllocateDescriptorSets(device_, &alloc, &descriptorSet_), "descriptor set");

        VkCommandPoolCreateInfo cmdPool{};
        cmdPool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cmdPool.queueFamilyIndex = family_;
        checkVk(vkCreateCommandPool(device_, &cmdPool, nullptr, &commandPool_), "command pool");
        VkCommandBufferAllocateInfo cmdAlloc{};
        cmdAlloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cmdAlloc.commandPool = commandPool_;
        cmdAlloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmdAlloc.commandBufferCount = 1;
        checkVk(vkAllocateCommandBuffers(device_, &cmdAlloc, &commandBuffer_), "command buffers");

        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        checkVk(vkCreateFence(device_, &fenceInfo, nullptr, &fence_), "fence");

        // Dummy 4-byte buffer for unused bindings.
        dummy_ = createBuffer(4);
        writeInitial(dummy_, 0u);
    }

    ~Gpu() {
        if (device_) vkDeviceWaitIdle(device_);
        for (auto& [path, pipeline] : pipelines_) vkDestroyPipeline(device_, pipeline, nullptr);
        destroyBuffer(dummy_);
        if (fence_) vkDestroyFence(device_, fence_, nullptr);
        if (commandPool_) vkDestroyCommandPool(device_, commandPool_, nullptr);
        if (descriptorPool_) vkDestroyDescriptorPool(device_, descriptorPool_, nullptr);
        if (pipelineLayout_) vkDestroyPipelineLayout(device_, pipelineLayout_, nullptr);
        if (layout_) vkDestroyDescriptorSetLayout(device_, layout_, nullptr);
        if (device_) vkDestroyDevice(device_, nullptr);
        if (instance_) vkDestroyInstance(instance_, nullptr);
    }

    Gpu(const Gpu&) = delete;
    Gpu& operator=(const Gpu&) = delete;

    // Run one dispatch. buffers[k] is binding k, passed in and read back.
    // push is copied verbatim as push constants (may be empty).
    void run(const char* spvPath, std::vector<std::vector<std::uint32_t>>& buffers,
             const std::vector<std::uint32_t>& push, std::uint32_t groupsX,
             std::uint32_t groupsY = 1) {
        if (buffers.empty() || buffers.size() > kMaxBindings)
            throw std::runtime_error("parity harness: buffer count out of range");
        if (push.size() * 4 > kMaxPushBytes)
            throw std::runtime_error("parity harness: push constants too large");

        std::vector<Buffer> created;
        created.reserve(buffers.size());
        for (auto& words : buffers) {
            Buffer b = createBuffer(std::max<std::size_t>(words.size() * 4, 4));
            if (!words.empty()) writeInitial(b, words.data(), words.size() * 4);
            created.push_back(b);
        }

        std::array<VkWriteDescriptorSet, kMaxBindings> writes{};
        std::array<VkDescriptorBufferInfo, kMaxBindings> infos{};
        for (std::uint32_t i = 0; i < kMaxBindings; ++i) {
            const Buffer& b = i < created.size() ? created[i] : dummy_;
            infos[i] = {b.handle, 0, b.size};
            writes[i] = {};
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = descriptorSet_;
            writes[i].dstBinding = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            writes[i].pBufferInfo = &infos[i];
        }
        vkUpdateDescriptorSets(device_, kMaxBindings, writes.data(), 0, nullptr);

        checkVk(vkResetCommandPool(device_, commandPool_, 0), "reset command pool");
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        checkVk(vkBeginCommandBuffer(commandBuffer_, &begin), "begin commands");
        vkCmdBindPipeline(commandBuffer_, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline(spvPath));
        vkCmdBindDescriptorSets(commandBuffer_, VK_PIPELINE_BIND_POINT_COMPUTE,
                                pipelineLayout_, 0, 1, &descriptorSet_, 0, nullptr);
        if (!push.empty())
            vkCmdPushConstants(commandBuffer_, pipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT,
                               0, static_cast<std::uint32_t>(push.size() * 4), push.data());
        vkCmdDispatch(commandBuffer_, groupsX, groupsY, 1);
        checkVk(vkEndCommandBuffer(commandBuffer_), "end commands");

        checkVk(vkResetFences(device_, 1, &fence_), "reset fence");
        VkSubmitInfo submit{};
        submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &commandBuffer_;
        checkVk(vkQueueSubmit(queue_, 1, &submit, fence_), "submit");
        checkVk(vkWaitForFences(device_, 1, &fence_, VK_TRUE, UINT64_MAX), "wait fence");

        for (std::size_t i = 0; i < created.size(); ++i) {
            if (!buffers[i].empty())
                readBack(created[i], buffers[i].data(), buffers[i].size() * 4);
            destroyBuffer(created[i]);
        }
    }

private:
    struct Buffer {
        VkBuffer handle{};
        VkDeviceMemory memory{};
        VkDeviceSize size{};
        void* mapped{};
    };

    Buffer createBuffer(VkDeviceSize size) {
        Buffer b;
        b.size = size;
        VkBufferCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = size;
        info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                     VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        checkVk(vkCreateBuffer(device_, &info, nullptr, &b.handle), "create buffer");
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device_, b.handle, &req);
        std::uint32_t type = memoryProps_.memoryTypeCount;
        for (std::uint32_t i = 0; i < memoryProps_.memoryTypeCount; ++i) {
            auto flags = memoryProps_.memoryTypes[i].propertyFlags;
            if ((req.memoryTypeBits & (1u << i)) &&
                (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) &&
                (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
                type = i;
                break;
            }
        }
        if (type == memoryProps_.memoryTypeCount)
            throw std::runtime_error("No host-visible memory type");
        VkMemoryAllocateInfo alloc{};
        alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        alloc.allocationSize = req.size;
        alloc.memoryTypeIndex = type;
        checkVk(vkAllocateMemory(device_, &alloc, nullptr, &b.memory), "allocate memory");
        checkVk(vkBindBufferMemory(device_, b.handle, b.memory, 0), "bind buffer");
        checkVk(vkMapMemory(device_, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped), "map memory");
        return b;
    }

    void writeInitial(const Buffer& b, const void* data, std::size_t bytes) {
        std::memcpy(b.mapped, data, bytes);
    }
    void writeInitial(const Buffer& b, std::uint32_t word) { writeInitial(b, &word, 4); }

    void readBack(const Buffer& b, void* data, std::size_t bytes) {
        std::memcpy(data, b.mapped, bytes);
    }

    void destroyBuffer(const Buffer& b) {
        if (b.mapped) vkUnmapMemory(device_, b.memory);
        if (b.handle) vkDestroyBuffer(device_, b.handle, nullptr);
        if (b.memory) vkFreeMemory(device_, b.memory, nullptr);
    }

    VkPipeline pipeline(const char* spvPath) {
        auto it = pipelines_.find(spvPath);
        if (it != pipelines_.end()) return it->second;
        std::ifstream file(spvPath, std::ios::binary | std::ios::ate);
        if (!file) throw std::runtime_error(std::string("Cannot open shader: ") + spvPath);
        auto size = static_cast<std::streamoff>(file.tellg());
        if (size <= 0 || size % 4)
            throw std::runtime_error(std::string("Bad SPIR-V size: ") + spvPath);
        std::vector<std::uint32_t> words(static_cast<std::size_t>(size / 4));
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(words.data()), size))
            throw std::runtime_error(std::string("Cannot read shader: ") + spvPath);
        VkShaderModuleCreateInfo mod{};
        mod.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        mod.codeSize = static_cast<std::size_t>(size);
        mod.pCode = words.data();
        VkShaderModule module{};
        checkVk(vkCreateShaderModule(device_, &mod, nullptr, &module), "shader module");
        VkPipelineShaderStageCreateInfo stage{};
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        stage.module = module;
        stage.pName = "main";
        VkComputePipelineCreateInfo pipe{};
        pipe.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipe.stage = stage;
        pipe.layout = pipelineLayout_;
        VkPipeline pipeline{};
        VkResult result = vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipe, nullptr,
                                                   &pipeline);
        vkDestroyShaderModule(device_, module, nullptr);
        checkVk(result, "create compute pipeline");
        pipelines_.emplace(spvPath, pipeline);
        return pipeline;
    }

    VkInstance instance_{};
    VkPhysicalDevice physical_{};
    VkPhysicalDeviceMemoryProperties memoryProps_{};
    VkDevice device_{};
    VkQueue queue_{};
    std::uint32_t family_{};
    VkDescriptorSetLayout layout_{};
    VkPipelineLayout pipelineLayout_{};
    VkDescriptorPool descriptorPool_{};
    VkDescriptorSet descriptorSet_{};
    VkCommandPool commandPool_{};
    VkCommandBuffer commandBuffer_{};
    VkFence fence_{};
    Buffer dummy_{};
    std::map<std::string, VkPipeline> pipelines_;
};

} // namespace byteexact

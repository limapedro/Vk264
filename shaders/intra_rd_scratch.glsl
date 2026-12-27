#ifndef VK264_INTRA_RD_SCRATCH_GLSL
#define VK264_INTRA_RD_SCRATCH_GLSL
// Scratch-only intra/P16 RD producer.  The transform/chroma routines are
// ported from the verified rd_pixels_gpu oracle; production buffers are not
// touched by the standalone harness.  The include is used by residual.comp
// after transform.glsl and rdcost.glsl; no production RD hook is implied.

const int IN_SRC_Y = 0, IN_SRC_U = 256, IN_SRC_V = 320;
const int IN_REF_Y = 384, IN_REF_U = 640, IN_REF_V = 704;
const int REF_BORDER = 0, REF_Y_STRIDE = 16, REF_C_STRIDE = 8;
const int OUT_PRED_Y = 32, OUT_PRED_U = 288, OUT_PRED_V = 352;
const int OUT_RECON_Y = 416, OUT_RECON_U = 672, OUT_RECON_V = 736;
const int OUT_LUMA4 = 800, OUT_CHROMA_DC = 1568, OUT_NNZ = 1584;
const int OUT_NNZ_WORDS = 256, OUT_LUMA16_DC = 1840, OUT_INTRA_WORDS = 1856;

const int scan8Table[51] = int[51](
    12,13,20,21,14,15,22,23,28,29,36,37,30,31,38,39,
    52,53,60,61,54,55,62,63,68,69,76,77,70,71,78,79,
    92,93,100,101,94,95,102,103,108,109,116,117,110,111,118,119,
    0,40,80);
const int scan4Table[16] = int[16](0,4,1,2,5,8,12,9,6,3,7,10,13,14,11,15);
const int intraBlockX[16] = int[16](0,1,0,1,2,3,2,3,0,1,0,1,2,3,2,3);
const int intraBlockY[16] = int[16](0,0,1,1,0,0,1,1,2,2,3,3,2,2,3,3);
const int intraBlockXy1d[16] = int[16](0,1,4,5,2,3,6,7,8,9,12,13,10,11,14,15);

shared uint rdInputWords[768];
shared uint rdOutputWords[1856];
shared int rdInitialNnz[120];
shared uint rdMb;
shared int rdIntraType;
// x264 uses mb_type offsets I=0, P=5 and B=23 for intra candidates.
// Keep this explicit: a P-slice candidate must not be priced or emitted with
// the I-slice prefix (and a future B candidate must not use the P prefix).
shared int rdIntraMbTypeOffset;
shared int rdI4PredictionY[256];
shared int rdI4Predicted[16], rdI4Actual[16];
shared int rdI16Mode, rdChromaMode;
// Inter P16 syntax state.  The scratch driver supplies the already-computed
// MVD and reference index; production can fill the same fields from its P16
// motion candidate without reimplementing motion prediction here.
shared int rdMvX, rdMvY, rdMvpX, rdMvpY;
shared int rdReference, rdRefCount, rdMvdX, rdMvdY;
shared int rdQp, rdLastQp, rdCbpLeft, rdCbpTop;
shared int rdCandidateBits, rdCandidateSsd, rdCandidateCost;
shared int rdRd16Bits, rdRd4Bits, rdRd16Ssd, rdRd4Ssd, rdRd16Cost, rdRd4Cost;

shared int workBlock[16];
shared int workScan[16];
shared int workBlocks[4][16];
shared int workDc[4];
shared int workOriginal[4];
shared int workResult[4];
shared int inverseOut[16];
shared int dctTmp[16];
shared int gCbpLuma, gCbpChroma;
shared int gLumaDecimated, gChromaDcOnly, gChromaEarly;
shared int intraBlocks[16][16];
shared int intraDc[16];
shared int intraDcQuant[16];
shared int intraDcDequant[16];
shared int intraDcTmp[16];

int srcY(int x, int y) { return int(rdInputWords[IN_SRC_Y + y * 16 + x]); }
int srcU(int x, int y) { return int(rdInputWords[IN_SRC_U + y * 8 + x]); }
int srcV(int x, int y) { return int(rdInputWords[IN_SRC_V + y * 8 + x]); }
int srcC(int channel, int x, int y) { return channel == 0 ? srcU(x,y) : srcV(x,y); }
int inputPredY(int x, int y) { return int(rdInputWords[IN_REF_Y + y * 16 + x]); }
int inputPredU(int x, int y) { return int(rdInputWords[IN_REF_U + y * 8 + x]); }
int inputPredV(int x, int y) { return int(rdInputWords[IN_REF_V + y * 8 + x]); }
int reconY(int x, int y) { return int(rdOutputWords[OUT_RECON_Y + y * 16 + x]); }
int reconU(int x, int y) { return int(rdOutputWords[OUT_RECON_U + y * 8 + x]); }
int reconV(int x, int y) { return int(rdOutputWords[OUT_RECON_V + y * 8 + x]); }
int reconC(int channel, int x, int y) { return channel == 0 ? reconU(x,y) : reconV(x,y); }

void setPredY(int x, int y, int v) {
    rdOutputWords[OUT_PRED_Y + y * 16 + x] = uint(v);
    rdOutputWords[OUT_RECON_Y + y * 16 + x] = uint(v);
}
void setPredU(int x, int y, int v) {
    rdOutputWords[OUT_PRED_U + y * 8 + x] = uint(v);
    rdOutputWords[OUT_RECON_U + y * 8 + x] = uint(v);
}
void setPredV(int x, int y, int v) {
    rdOutputWords[OUT_PRED_V + y * 8 + x] = uint(v);
    rdOutputWords[OUT_RECON_V + y * 8 + x] = uint(v);
}
void setReconC(int channel, int x, int y, int v) {
    if (channel == 0) rdOutputWords[OUT_RECON_U + y * 8 + x] = uint(v);
    else rdOutputWords[OUT_RECON_V + y * 8 + x] = uint(v);
}
int coefficient(int block, int i) { return int(rdOutputWords[OUT_LUMA4 + block * 16 + i]); }
void setCoefficient(int block, int i, int v) { rdOutputWords[OUT_LUMA4 + block * 16 + i] = uint(v); }
void clearCoefficient(int block) { for (int i=0; i<16; ++i) setCoefficient(block,i,0); }
void setChromaDc(int channel, int i, int v) { rdOutputWords[OUT_CHROMA_DC + channel * 8 + i] = uint(v); }
int rdChromaDc(int channel, int i) { return int(rdOutputWords[OUT_CHROMA_DC + channel * 8 + i]); }
void setNnzBlock(int block, int value) { rdOutputWords[OUT_NNZ + scan8Table[block]] = uint(value); }
int getNnzBlock(int block) { return int(rdOutputWords[OUT_NNZ + scan8Table[block]]); }



// ---- clip8 ----
int clip8(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }


// ---- ashift ----
int ashift(int v, int s) {
    if (s == 0 || v == 0) return v;
    if (v >= 0) return v >> s;
    int magnitude = -v;
    int rounded = (magnitude + ((1 << s) - 1)) >> s;
    return -rounded;
}


// ---- dct4 ----
void dct4(inout int d[16]) {
    for (int i=0; i<4; ++i) {
        int s03=d[i*4+0]+d[i*4+3], s12=d[i*4+1]+d[i*4+2];
        int d03=d[i*4+0]-d[i*4+3], d12=d[i*4+1]-d[i*4+2];
        dctTmp[0*4+i]=s03+s12;
        dctTmp[1*4+i]=2*d03+d12;
        dctTmp[2*4+i]=s03-s12;
        dctTmp[3*4+i]=d03-2*d12;
    }
    for (int i=0; i<4; ++i) {
        int s03=dctTmp[i*4+0]+dctTmp[i*4+3];
        int s12=dctTmp[i*4+1]+dctTmp[i*4+2];
        int d03=dctTmp[i*4+0]-dctTmp[i*4+3];
        int d12=dctTmp[i*4+1]-dctTmp[i*4+2];
        d[i*4+0]=s03+s12;
        d[i*4+1]=2*d03+d12;
        d[i*4+2]=s03-s12;
        d[i*4+3]=d03-2*d12;
    }
}


// ---- scanBlock ----
void scanBlock(in int natural[16], out int scanned[16]) {
    for (int i=0; i<16; ++i) scanned[i]=natural[scan4Table[i]];
}


// ---- quantBlock ----
bool quantBlock(inout int block[16], int qp) {
    bool nonzero=false;
    for (int i=0; i<16; ++i) {
        block[i]=quantize(block[i],qp,i,0,rdIntraType!=0);
        nonzero = nonzero || block[i] != 0;
    }
    return nonzero;
}


// ---- dequantExact ----
int dequantExact(int value, int qp, int index) {
    int dmf=inverseScale[3*(qp%6)+category(index)]*16;
    int qbits=qp/6-4;
    int product=value*dmf;
    if (qbits>=0) return product*(1<<qbits);
    return ashift(product+(1<<(-qbits-1)),-qbits);
}


// ---- dequantBlock ----
void dequantBlock(inout int block[16], int qp) {
    for (int i=0; i<16; ++i) block[i]=dequantExact(block[i],qp,i);
}


// ---- decimateScoreOffset ----
int decimateScoreOffset(in int coefficients[16], int offset, int count) {
    int index=offset+count-1;
    while (index>=offset && coefficients[index]==0) --index;
    int score=0;
    while (index>=offset) {
        uint level=uint(coefficients[index--]+1);
        if (level>2u) return 9;
        int run=0;
        while (index>=offset && coefficients[index]==0) { --index; ++run; }
        score += decimateTable4[run];
    }
    return score;
}


// ---- makeLumaBlock ----
// P16 uses the current reconstruction, initialized to the supplied inter
// prediction.  This is the same block ordering as rd_pixels_gpu.comp.
void makeLumaBlock(int index) {
    int group=index>>2, local=index&3;
    int gx=(group&1)*8, gy=(group>>1)*8;
    int bx=gx+(local&1)*4, by=gy+(local>>1)*4;
    for (int y=0; y<4; ++y) for (int x=0; x<4; ++x)
        workBlock[y*4+x]=srcY(bx+x,by+y)-reconY(bx+x,by+y);
    dct4(workBlock);
}


// ---- makeChromaBlocks ----
void makeChromaBlocks(int channel) {
    for (int i=0; i<4; ++i) {
        int bx=(i&1)*4, by=(i>>1)*4;
        for (int y=0; y<4; ++y) for (int x=0; x<4; ++x)
            workBlocks[i][y*4+x]=srcC(channel,bx+x,by+y)-reconC(channel,bx+x,by+y);
        dct4(workBlocks[i]);
    }
    // dct2x2dc: retain the four DC values and remove them from AC blocks.
    int d0=workBlocks[0][0]+workBlocks[1][0];
    int d1=workBlocks[2][0]+workBlocks[3][0];
    int d2=workBlocks[0][0]-workBlocks[1][0];
    int d3=workBlocks[2][0]-workBlocks[3][0];
    workDc[0]=d0+d1; workDc[1]=d0-d1;
    workDc[2]=d2+d3; workDc[3]=d2-d3;
    for (int i=0; i<4; ++i) workBlocks[i][0]=0;
}


// ---- copyScannedBlock ----
void copyScannedBlock(int block) {
    for (int i=0; i<16; ++i) setCoefficient(block,i,workScan[i]);
}


// ---- copyScannedDc ----
void copyScannedDc(int channel) {
    for (int i=0; i<8; ++i) setChromaDc(channel,i,0);
    setChromaDc(channel,0,workDc[0]);
    setChromaDc(channel,1,workDc[2]);
    setChromaDc(channel,2,workDc[1]);
    setChromaDc(channel,3,workDc[3]);
}


// ---- quantWorkDc ----
bool quantWorkDc(int qp) {
    bool nonzero=false;
    for (int i=0; i<4; ++i) {
        workDc[i]=quantize(workDc[i],qp,0,1,rdIntraType!=0);
        nonzero = nonzero || workDc[i] != 0;
    }
    return nonzero;
}


// ---- chromaDmf ----
int chromaDmf(int qp) {
    return (inverseScale[3*(qp%6)+0]*16) << (qp/6);
}


// ---- optimizeIdctDequant2x2 ----
void optimizeIdctDequant2x2(in int dc[4], int dmf, out int result[4]) {
    int d0=dc[0]+dc[1], d1=dc[2]+dc[3];
    int d2=dc[0]-dc[1], d3=dc[2]-dc[3];
    result[0]=ashift((d0+d1)*dmf,5)+32;
    result[1]=ashift((d0-d1)*dmf,5)+32;
    result[2]=ashift((d2+d3)*dmf,5)+32;
    result[3]=ashift((d2-d3)*dmf,5)+32;
}


// ---- optimizeChromaRound ----
bool optimizeChromaRound(in int reference[4], in int dc[4], int dmf) {
    optimizeIdctDequant2x2(dc,dmf,workResult);
    int sum=0;
    for (int i=0; i<4; ++i) sum |= reference[i]^workResult[i];
    return ashift(sum,6)!=0;
}


// ---- optimizeChromaDc ----
bool optimizeChromaDc(inout int dc[4], int qp) {
    int dmf=chromaDmf(qp);
    if (dmf>32*64) return true;
    optimizeIdctDequant2x2(dc,dmf,workOriginal);
    int sum=0;
    for (int i=0; i<4; ++i) sum |= workOriginal[i];
    if (ashift(sum,6)==0) return false;
    bool changed=false;
    for (int coefficient=3; coefficient>=0; --coefficient) {
        int level=dc[coefficient];
        int sign=level<0?-1:1;
        while (level!=0) {
            dc[coefficient]=level-sign;
            if (optimizeChromaRound(workOriginal,dc,dmf)) {
                changed=true;
                dc[coefficient]=level;
                break;
            }
            level-=sign;
        }
    }
    return changed;
}


// ---- idctDequant2x2Dconly ----
void idctDequant2x2Dconly(in int dc[4], int qp, out int result[4]) {
    int dmf=chromaDmf(qp);
    int d0=dc[0]+dc[1], d1=dc[2]+dc[3];
    int d2=dc[0]-dc[1], d3=dc[2]-dc[3];
    result[0]=ashift((d0+d1)*dmf,5);
    result[1]=ashift((d0-d1)*dmf,5);
    result[2]=ashift((d2+d3)*dmf,5);
    result[3]=ashift((d2-d3)*dmf,5);
}


// ---- idctDequant2x2DcToBlocks ----
void idctDequant2x2DcToBlocks(in int dc[4], int qp) {
    idctDequant2x2Dconly(dc,qp,workResult);
    for (int i=0; i<4; ++i) workBlocks[i][0]=workResult[i];
}


// ---- inverseBlockCpu ----
void inverseBlockCpu(in int block[16], out int residual[16]) {
    for (int i=0; i<4; ++i) {
        int s02=block[0*4+i]+block[2*4+i];
        int d02=block[0*4+i]-block[2*4+i];
        int s13=block[1*4+i]+ashift(block[3*4+i],1);
        int d13=ashift(block[1*4+i],1)-block[3*4+i];
        dctTmp[i*4+0]=s02+s13;
        dctTmp[i*4+1]=d02+d13;
        dctTmp[i*4+2]=d02-d13;
        dctTmp[i*4+3]=s02-s13;
    }
    for (int i=0; i<4; ++i) {
        int s02=dctTmp[0*4+i]+dctTmp[2*4+i];
        int d02=dctTmp[0*4+i]-dctTmp[2*4+i];
        int s13=dctTmp[1*4+i]+ashift(dctTmp[3*4+i],1);
        int d13=ashift(dctTmp[1*4+i],1)-dctTmp[3*4+i];
        residual[0*4+i]=ashift(s02+s13+32,6);
        residual[1*4+i]=ashift(d02+d13+32,6);
        residual[2*4+i]=ashift(d02-d13+32,6);
        residual[3*4+i]=ashift(s02-s13+32,6);
    }
}


// ---- addBlock ----
void addBlock(int channel, int bx, int by, in int block[16]) {
    inverseBlockCpu(block,inverseOut);
    for (int y=0; y<4; ++y) for (int x=0; x<4; ++x) {
        int old = channel<0 ? reconY(bx+x,by+y) : reconC(channel,bx+x,by+y);
        int value=clip8(old+inverseOut[y*4+x]);
        if (channel<0) {
            rdOutputWords[OUT_RECON_Y+(by+y)*16+bx+x]=uint(value);
        } else setReconC(channel,bx+x,by+y,value);
    }
}


// ---- addChromaDc ----
void addChromaDc(int channel, in int dc[4]) {
    for (int i=0; i<4; ++i) {
        int value=ashift(dc[i]+32,6);
        int bx=(i&1)*4, by=(i>>1)*4;
        for (int y=0; y<4; ++y) for (int x=0; x<4; ++x)
            setReconC(channel,bx+x,by+y,clip8(reconC(channel,bx+x,by+y)+value));
    }
}


// ---- chromaVariance ----
void chromaVariance(out int predictionSsd[2], out int variance) {
    int sumU=0,sumV=0,squareU=0,squareV=0;
    for (int y=0; y<8; ++y) for (int x=0; x<8; ++x) {
        int du=srcU(x,y)-reconU(x,y), dv=srcV(x,y)-reconV(x,y);
        sumU+=du; sumV+=dv;
        squareU+=du*du; squareV+=dv*dv;
    }
    predictionSsd[0]=squareU; predictionSsd[1]=squareV;
    variance=squareU-((sumU*sumU)>>6)+squareV-((sumV*sumV)>>6);
}


// ---- encodeLuma (inter P16) ----
// Direct port of the verified rd_pixels P16 whole-macroblock decimation path.
void encodeLuma(int qp) {
    int decimateMb=0, planeCbp=0;
    bool anyNonzero=false, anyGroupSuppressed=false;
    for (int group=0; group<4; ++group) {
        int groupScore=0, mask=0;
        for (int local=0; local<4; ++local) {
            int index=group*4+local;
            makeLumaBlock(index);
            if (!quantBlock(workBlock,qp)) {
                clearCoefficient(index);
                setNnzBlock(index,0);
                continue;
            }
            mask |= 1<<local;
            anyNonzero=true;
            scanBlock(workBlock,workScan);
            copyScannedBlock(index);
            dequantBlock(workBlock,qp);
            if (groupScore<6) groupScore += decimateScoreOffset(workScan,0,16);
            setNnzBlock(index,1);
        }
        if (mask!=0) {
            decimateMb += groupScore;
            if (groupScore<4) {
                for (int local=0; local<4; ++local) setNnzBlock(group*4+local,0);
                anyGroupSuppressed=true;
            } else planeCbp |= 1<<group;
        }
    }
    if (decimateMb<6) {
        planeCbp=0;
        for (int i=0; i<16; ++i) setNnzBlock(i,0);
        if (anyNonzero) anyGroupSuppressed=true;
    } else {
        gCbpLuma |= planeCbp;
        for (int group=0; group<4; ++group) {
            if ((planeCbp&(1<<group))==0) continue;
            for (int local=0; local<4; ++local) {
                int index=group*4+local;
                makeLumaBlock(index);
                quantBlock(workBlock,qp);
                dequantBlock(workBlock,qp);
                int gx=(group&1)*8, gy=(group>>1)*8;
                int bx=gx+(local&1)*4, by=gy+(local>>1)*4;
                addBlock(-1,bx,by,workBlock);
            }
        }
    }
    gLumaDecimated=anyGroupSuppressed?1:0;
}


// ---- encodeChromaChannel ----
void encodeChromaChannel(int channel, int qp, inout bool anyAc, inout bool anyDc) {
    makeChromaBlocks(channel);
    int decimateValue=rdIntraType==0?0:7, acMask=0;
    for (int local=0; local<4; ++local) {
        int index=16+channel*16+local;
        if (!quantBlock(workBlocks[local],qp)) {
            clearCoefficient(index);
            setNnzBlock(index,0);
            continue;
        }
        acMask|=1<<local;
        scanBlock(workBlocks[local],workScan);
        copyScannedBlock(index);
        dequantBlock(workBlocks[local],qp);
        if (rdIntraType==0 && decimateValue<7) decimateValue += decimateScoreOffset(workScan,1,15);
        setNnzBlock(index,1);
    }
    bool nonzeroDc=quantWorkDc(qp);
    setNnzBlock(49+channel,nonzeroDc?1:0);

    if (decimateValue<7 || acMask==0) {
        for (int local=0; local<4; ++local) setNnzBlock(16+channel*16+local,0);
        if (!nonzeroDc) return;
        if (!optimizeChromaDc(workDc,qp)) {
            setNnzBlock(49+channel,0);
            return;
        }
        copyScannedDc(channel);
        idctDequant2x2Dconly(workDc,qp,workResult);
        addChromaDc(channel,workResult);
        anyDc=true;
        return;
    }

    anyAc=true;
    if (nonzeroDc) {
        copyScannedDc(channel);
        idctDequant2x2DcToBlocks(workDc,qp);
        anyDc=true;
    }
    for (int i=0; i<4; ++i) {
        int bx=(i&1)*4, by=(i>>1)*4;
        addBlock(channel,bx,by,workBlocks[i]);
    }
}


// ---- encodeChromaEarly ----
void encodeChromaEarly(int qp) {
    int predictionSsd[2], variance;
    chromaVariance(predictionSsd,variance);
    int threshold=(lambda2Qp(qp)+32)>>6;
    gChromaEarly=1;
    setNnzBlock(49,0); setNnzBlock(50,0);
    bool encodedDc=false;
    if (qp>=18 && variance<threshold*4) {
        for (int channel=0; channel<2; ++channel) {
            if (predictionSsd[channel]<=threshold) continue;
            makeChromaBlocks(channel);
            if (!quantWorkDc(qp) || !optimizeChromaDc(workDc,qp)) continue;
            setNnzBlock(49+channel,1);
            copyScannedDc(channel);
            idctDequant2x2Dconly(workDc,qp,workResult);
            addChromaDc(channel,workResult);
            encodedDc=true;
        }
    }
    gCbpChroma=encodedDc?1:0;
    gChromaDcOnly=encodedDc?1:0;
}


// ---- encodeChroma ----
void encodeChroma(int lumaQp) {
    int qp=chromaQp(lumaQp);
    int predictionSsd[2], variance;
    chromaVariance(predictionSsd,variance);
    int threshold=(lambda2Qp(qp)+32)>>6;
    if (rdIntraType==0 && qp>=18 && variance<threshold*4) {
        encodeChromaEarly(qp);
        return;
    }
    bool anyAc=false, anyDc=false;
    encodeChromaChannel(0,qp,anyAc,anyDc);
    encodeChromaChannel(1,qp,anyAc,anyDc);
    int cbp=anyAc?1:0;
    cbp += ((anyDc?1:0)|cbp);
    gCbpChroma=cbp;
    gChromaDcOnly=(cbp==1)?1:0;
}


// ---- makeIntraI4Block ----
void makeIntraI4Block(int index) {
    int bx=intraBlockX[index]*4, by=intraBlockY[index]*4;
    for (int y=0; y<4; ++y) for (int x=0; x<4; ++x)
        workBlock[y*4+x]=srcY(bx+x,by+y)-inputPredY(bx+x,by+y);
    dct4(workBlock);
}


// ---- makeIntraBlocks ----
void makeIntraBlocks() {
    for (int index=0; index<16; ++index) {
        int group=index>>2, local=index&3;
        int gx=(group&1)*8, gy=(group>>1)*8;
        int bx=gx+(local&1)*4, by=gy+(local>>1)*4;
        for (int y=0; y<4; ++y) for (int x=0; x<4; ++x)
            workBlock[y*4+x]=srcY(bx+x,by+y)-inputPredY(bx+x,by+y);
        dct4(workBlock);
        for (int i=0; i<16; ++i) intraBlocks[index][i]=workBlock[i];
        intraDc[intraBlockXy1d[index]]=workBlock[0];
        intraBlocks[index][0]=0;
    }
}


// ---- dctIntraDc ----
void dctIntraDc() {
    for (int i=0; i<4; ++i) {
        int s01=intraDc[i*4+0]+intraDc[i*4+1];
        int d01=intraDc[i*4+0]-intraDc[i*4+1];
        int s23=intraDc[i*4+2]+intraDc[i*4+3];
        int d23=intraDc[i*4+2]-intraDc[i*4+3];
        intraDcTmp[0*4+i]=s01+s23;
        intraDcTmp[1*4+i]=s01-s23;
        intraDcTmp[2*4+i]=d01-d23;
        intraDcTmp[3*4+i]=d01+d23;
    }
    for (int i=0; i<4; ++i) {
        int s01=intraDcTmp[i*4+0]+intraDcTmp[i*4+1];
        int d01=intraDcTmp[i*4+0]-intraDcTmp[i*4+1];
        int s23=intraDcTmp[i*4+2]+intraDcTmp[i*4+3];
        int d23=intraDcTmp[i*4+2]-intraDcTmp[i*4+3];
        intraDcQuant[i*4+0]=ashift(s01+s23+1,1);
        intraDcQuant[i*4+1]=ashift(s01-s23+1,1);
        intraDcQuant[i*4+2]=ashift(d01-d23+1,1);
        intraDcQuant[i*4+3]=ashift(d01+d23+1,1);
    }
}


// ---- idctIntraDc ----
void idctIntraDc() {
    for (int i=0; i<4; ++i) {
        int s01=intraDcQuant[i*4+0]+intraDcQuant[i*4+1];
        int d01=intraDcQuant[i*4+0]-intraDcQuant[i*4+1];
        int s23=intraDcQuant[i*4+2]+intraDcQuant[i*4+3];
        int d23=intraDcQuant[i*4+2]-intraDcQuant[i*4+3];
        intraDcTmp[0*4+i]=s01+s23;
        intraDcTmp[1*4+i]=s01-s23;
        intraDcTmp[2*4+i]=d01-d23;
        intraDcTmp[3*4+i]=d01+d23;
    }
    for (int i=0; i<4; ++i) {
        int s01=intraDcTmp[i*4+0]+intraDcTmp[i*4+1];
        int d01=intraDcTmp[i*4+0]-intraDcTmp[i*4+1];
        int s23=intraDcTmp[i*4+2]+intraDcTmp[i*4+3];
        int d23=intraDcTmp[i*4+2]-intraDcTmp[i*4+3];
        intraDcDequant[i*4+0]=s01+s23;
        intraDcDequant[i*4+1]=s01-s23;
        intraDcDequant[i*4+2]=d01-d23;
        intraDcDequant[i*4+3]=d01+d23;
    }
}


// ---- dequantIntraDc ----
void dequantIntraDc(int qp) {
    int dmf=inverseScale[3*(qp%6)+0]*16;
    int qbits=qp/6-6;
    for (int i=0; i<16; ++i) {
        int product=intraDcDequant[i]*dmf;
        if (qbits>=0) intraDcDequant[i]=product*(1<<qbits);
        else intraDcDequant[i]=ashift(product+(1<<(-qbits-1)),-qbits);
    }
}


// ---- encodeIntraI16 ----
void encodeIntraI16(int qp) {
    makeIntraBlocks();
    for (int i=0; i<16; ++i) intraDcDequant[i]=0;
    int decimateValue=0, blockCbp=0;
    bool anyAc=false;
    for (int index=0; index<16; ++index) {
        if (!quantBlock(intraBlocks[index],qp)) {
            clearCoefficient(index);
            setNnzBlock(index,0);
            continue;
        }
        anyAc=true;
        blockCbp=0xf;
        scanBlock(intraBlocks[index],workScan);
        copyScannedBlock(index);
        dequantBlock(intraBlocks[index],qp);
        if (decimateValue<6) decimateValue+=decimateScoreOffset(workScan,1,15);
        setNnzBlock(index,1);
    }
    // x264_macroblock_thread_init(): b_dct_decimate is disabled for I
    // slices, even when --dct-decimate is enabled for P/B slices.  Applying
    // decimation to an IDR I16 candidate changes both CBP and reconstruction.
    if (!idr() && decimateValue<6) {
        for (int index=0; index<16; ++index) setNnzBlock(index,0);
        blockCbp=0;
        gLumaDecimated=anyAc?1:0;
    } else {
        gCbpLuma=blockCbp;
        gLumaDecimated=0;
    }

    dctIntraDc();
    bool nonzeroDc=false;
    for (int i=0; i<16; ++i) {
        intraDcQuant[i]=quantize(intraDcQuant[i],qp,0,1,true);
        nonzeroDc=nonzeroDc||intraDcQuant[i]!=0;
    }
    setNnzBlock(48,nonzeroDc?1:0);
    if (nonzeroDc) {
        scanBlock(intraDcQuant,workScan);
        for (int i=0; i<16; ++i) rdOutputWords[OUT_LUMA16_DC+i]=uint(workScan[i]);
        idctIntraDc();
        dequantIntraDc(qp);
    }

    if (blockCbp!=0) {
        for (int index=0; index<16; ++index)
            intraBlocks[index][0]=intraDcDequant[intraBlockXy1d[index]];
        for (int group=0; group<4; ++group) for (int local=0; local<4; ++local) {
            int index=group*4+local;
            int bx=(group&1)*8+(local&1)*4;
            int by=(group>>1)*8+(local>>1)*4;
            addBlock(-1,bx,by,intraBlocks[index]);
        }
    } else if (nonzeroDc) {
        for (int group=0; group<4; ++group) for (int local=0; local<4; ++local) {
            int index=group*4+local;
            int bx=(group&1)*8+(local&1)*4;
            int by=(group>>1)*8+(local>>1)*4;
            int value=ashift(intraDcDequant[intraBlockXy1d[index]]+32,6);
            for (int y=0; y<4; ++y) for (int x=0; x<4; ++x)
                rdOutputWords[OUT_RECON_Y+(by+y)*16+bx+x]=uint(clip8(reconY(bx+x,by+y)+value));
        }
    }
}


// ---- encodeIntraI4 ----
void encodeIntraI4(int qp) {
    for (int index=0; index<16; ++index) {
        makeIntraI4Block(index);
        if (!quantBlock(workBlock,qp)) {
            clearCoefficient(index);
            setNnzBlock(index,0);
            continue;
        }
        scanBlock(workBlock,workScan);
        copyScannedBlock(index);
        dequantBlock(workBlock,qp);
        setNnzBlock(index,1);
        gCbpLuma|=1<<(index>>2);
        addBlock(-1,intraBlockX[index]*4,intraBlockY[index]*4,workBlock);
    }
}


// ---- ssdLuma ----
int ssdLuma() {
    int sum=0;
    for (int y=0; y<16; ++y) for (int x=0; x<16; ++x) {
        int d=srcY(x,y)-reconY(x,y); sum+=d*d;
    }
    return sum;
}


// ---- ssdChroma ----
int ssdChroma(int channel) {
    int sum=0;
    for (int y=0; y<8; ++y) for (int x=0; x<8; ++x) {
        int d=srcC(channel,x,y)-reconC(channel,x,y); sum+=d*d;
    }
    return sum;
}


// ---- loadIntraPrediction ----
void loadIntraPrediction() {
    for (int y = 0; y < 16; ++y) for (int x = 0; x < 16; ++x)
        setPredY(x,y,inputPredY(x,y));
    for (int y = 0; y < 8; ++y) for (int x = 0; x < 8; ++x) {
        setPredU(x,y,inputPredU(x,y));
        setPredV(x,y,inputPredV(x,y));
    }
}


const int rdIntraCbpGolomb[48] = int[48](
    3,29,30,17,31,18,37,8,32,38,19,9,20,10,11,2,
    16,33,34,21,35,22,39,4,36,40,23,5,24,6,7,1,
    41,42,43,25,44,26,46,12,45,47,27,13,28,14,15,0);

// cbp_to_golomb[chroma=1][is_intra=0] for 4:2:0 P/B macroblocks.
const int rdInterCbpGolomb[48] = int[48](
    0,2,3,7,4,8,17,13,5,18,9,14,10,15,16,11,
    1,32,33,36,34,37,44,40,35,45,38,41,39,42,43,19,
    6,24,25,20,26,21,46,28,27,47,22,29,23,30,31,12);

int rdPredictNonZero(int block) {
    int scan = scan8Table[block];
    int za = int(rdOutputWords[OUT_NNZ + scan - 1]);
    int zb = int(rdOutputWords[OUT_NNZ + scan - 8]);
    int result = za + zb;
    if (result < 128) result = (result + 1) >> 1;
    return result & 127;
}
int rdCtIndex(int value) {
    const int table[17] = int[17](0,0,1,1,2,2,2,2,3,3,3,3,3,3,3,3,3);
    return table[clamp(value, 0, 16)];
}
int rdBlockBits(int block, int category, int first, int count, bool chromaDc) {
    int samples[16];
    for (int i=0; i<16; ++i) samples[i] = 0;
    for (int i=0; i<count; ++i) {
        if (block == 48) samples[i] = int(rdOutputWords[OUT_LUMA16_DC + first + i]);
        else if (block >= 49) samples[i] = int(rdOutputWords[OUT_CHROMA_DC + (block - 49) * 8 + first + i]);
        else samples[i] = coefficient(block, first + i);
        // I16 AC and chroma AC writers pass data()+1 in x264.  The scratch
        // coefficient array is already in scan order, so `first` is exactly
        // that offset; keep it in the sample fetch above.
    }
    // x264's block_residual uses the neighbour index for LUMA_DC as block 0,
    // and the block index itself for every other category.  CAVLC writes the
    // total number of nonzero coefficients back to the current block's NNZ.
    int contextBlock = category == 0 ? 0 : block;
    // cavlcBlockBits expects the unmapped neighbour sum and performs ct_index
    // itself.  Passing rdCtIndex here would select the token table twice.
    int nc = category == 3 ? 4 : rdPredictNonZero(contextBlock);
    int bits = 0;
    if (getNnzBlock(block) == 0) {
        // The C writer emits only coeff0_token when NNZ is zero, even if a
        // decimated block still has stale coefficient storage.
        for (int i=0; i<count; ++i) samples[i] = 0;
        bits = cavlcBlockBits(samples, nc, count, chromaDc);
    } else {
        bits = cavlcBlockBits(samples, nc, count, chromaDc);
        int total = 0;
        for (int i=0; i<count; ++i) total += int(samples[i] != 0);
        setNnzBlock(block, total);
    }
    return bits;
}
int rdResidualBits() {
    int bits = 0;
    if (rdIntraType == 1) {
        bits += rdBlockBits(48, 0, 0, 16, false);
        if (gCbpLuma != 0)
            for (int block=0; block<16; ++block) bits += rdBlockBits(block, 1, 1, 15, false);
        // rdBlockBits applies `first` to the stored scanned array.  For I16
        // AC this is coefficient 1, exactly like x264's data()+1 call.
    } else if (gCbpLuma != 0) {
        for (int group=0; group<4; ++group) if ((gCbpLuma & (1 << group)) != 0)
            for (int local=0; local<4; ++local)
                bits += rdBlockBits(group * 4 + local, 2, 0, 16, false);
    }
    if (gCbpChroma != 0) {
        bits += rdBlockBits(49, 3, 0, 4, true);
        bits += rdBlockBits(50, 3, 0, 4, true);
        if (gCbpChroma == 2) {
            for (int block=16; block<20; ++block) bits += rdBlockBits(block, 4, 1, 15, false);
            for (int block=32; block<36; ++block) bits += rdBlockBits(block, 4, 1, 15, false);
        }
    }
    return bits;
}
int rdHeaderBits() {
    int bits = 0;
    if (rdIntraType == 0) {
        // P_L0/D_16x16: ue(0), optional reference TE, and the two MVD SEs.
        bits += bsSizeUe(0);
        if (rdRefCount > 1) bits += bsSizeTe(rdRefCount - 1, rdReference);
        bits += bsSizeSe(rdMvdX);
        bits += bsSizeSe(rdMvdY);
        bits += bsSizeUe(rdInterCbpGolomb[(gCbpChroma << 4) | gCbpLuma]);
        if ((gCbpLuma | gCbpChroma) != 0) {
            int delta = rdQp - rdLastQp;
            if (delta < -26) delta += 52;
            else if (delta > 25) delta -= 52;
            bits += bsSizeSe(delta);
        }
        return bits;
    }
    if (rdIntraType == 1) {
        int mbType = rdIntraMbTypeOffset + 1 + rdI16Mode + gCbpChroma * 4 + (gCbpLuma == 0 ? 0 : 12);
        bits += bsSizeUe(mbType);
    } else {
        bits += bsSizeUe(rdIntraMbTypeOffset);
        for (int i=0; i<16; ++i) {
            int predicted = rdI4Predicted[i], mode = rdI4Actual[i];
            bits += predicted == mode ? 1 : 4;
        }
        bits += bsSizeUe(rdIntraCbpGolomb[(gCbpChroma << 4) | gCbpLuma]);
    }
    bits += bsSizeUe(rdChromaMode);
    if (rdIntraType == 1 || (gCbpLuma | gCbpChroma) != 0) bits += bsSizeSe(0);
    return bits;
}
void rdFinishCandidate(int qp) {
    int sy = ssdLuma(), su = ssdChroma(0), sv = ssdChroma(1);
    rdCandidateSsd = sy + (((su + sv) * 256 + 128) >> 8);
    rdCandidateBits = rdHeaderBits() + rdResidualBits();
    rdCandidateCost = rdCandidateSsd + rdBitCost(qp, rdCandidateBits);
}
void rdClearCandidate() {
    for (int i=0; i<OUT_INTRA_WORDS; ++i) rdOutputWords[i] = 0u;
    for (int i=0; i<120; ++i) rdOutputWords[OUT_NNZ + i] = uint(rdInitialNnz[i]);
    for (int block=0; block<51; ++block) setNnzBlock(block, 0);
    gCbpLuma = 0; gCbpChroma = 0;
    gLumaDecimated = 0; gChromaDcOnly = 0; gChromaEarly = 0;
    loadIntraPrediction();
}
void rdRunCandidate(int type, int qp) {
    rdIntraType = type;
    rdClearCandidate();
    if (type == 0) encodeLuma(qp);
    else if (type == 1) encodeIntraI16(qp);
    else encodeIntraI4(qp);
    encodeChroma(qp);
    rdFinishCandidate(qp);
}

#endif

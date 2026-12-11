// Byte-exact parity driver for the lossless branches of
// x264-vulkan/encoder/macroblock.c (+ macroblock.h lossless helpers).
// The C reference below transcribes those functions (predict.c predictor
// bodies and dct.c zigzag_sub_* bodies included) onto the same compact
// buffer layout the shader uses; strides are the only adaptation.
#include "../harness/parity_harness.hpp"
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>
using std::uint32_t; using std::int32_t;
static const int FSTRIDE = 32, FORIGIN = 40, FPLANE = 544;
static const int SRC_SZ = 1024, FDEC_SZ = 3*544, COEFF_SZ = 2048, OUT_SZ = 256;
static const uint8_t scan8_[51] = {
 12,13,20,21,14,15,22,23,28,29,36,37,30,31,38,39,
 52,53,60,61,54,55,62,63,68,69,76,77,70,71,78,79,
 92,93,100,101,94,95,102,103,108,109,116,117,110,111,118,119, 0,40,80 };
static const int scan4f[16] = {0,4,1,2,5,8,12,9,6,3,7,10,13,14,11,15};
static const int scan4fld[16] = {0,1,4,2,3,5,6,7,8,9,10,11,12,13,14,15};
static const int scan8f[64] = {
 0,8,1,2,9,16,24,17,10,3,4,11,18,25,32,40,33,26,19,12,5,6,13,20,
 27,34,41,48,56,49,42,35,28,21,14,7,15,22,29,36,43,50,57,58,51,44,
 37,30,23,31,38,45,52,59,60,53,46,39,47,54,61,62,55,63 };
static const int scan8fld_[64] = {
 0,1,2,8,9,3,4,10,16,11,5,6,7,12,17,24,18,13,14,15,19,25,32,26,
 20,21,22,23,27,33,40,34,28,29,30,31,35,41,48,42,36,37,38,39,43,49,
 50,44,45,46,47,51,56,57,52,53,54,55,58,59,60,61,62,63 };
static const uint8_t yx1d[16] = {0,4,1,5,8,12,9,13,2,6,3,7,10,14,11,15};
static const int lossDc422[8] = {0,2,1,5,3,6,4,7};
static int scan4(int i,int f){ return f?scan4fld[i]:scan4f[i]; }
static int scan8s(int i,int f){ return f?scan8fld_[i]:scan8f[i]; }
static void blkXY(int i,int&bx,int&by){ bx=(i&1)|(((i>>2)&1)<<1); by=((i>>1)&1)|(((i>>3)&1)<<1); }

struct Buf { std::vector<uint32_t> src, fdec, coeff, out; };
static int32_t S(const Buf&b,int i){ return (int32_t)b.src[i]; }
// src kinds 0=luma16, 1=chroma compact plane=ch, 2=444 plane p
static int srcPix(const Buf&b,int kind,int plane,int x,int y){
  if(kind==1) return S(b,256+plane*128+y*8+x);
  if(kind==2) return S(b,plane*256+y*16+x);
  return S(b,y*16+x);
}
static int srcCoord(const Buf&b,int x,int y){
  if(y<0) return S(b,512+x);
  if(x<0) return S(b,528+y);
  return S(b,y*16+x);
}
static int* fplane(Buf&b,int p){ return (int32_t*)&b.fdec[p*FPLANE+FORIGIN]; }
static const int* cfplane(const Buf&b,int p){ return (const int32_t*)&b.fdec[p*FPLANE+FORIGIN]; }
static int fpix(const Buf&b,int p,int x,int y){ return cfplane(b,p)[y*FSTRIDE+x]; }
static void setfpix(Buf&b,int p,int x,int y,int v){ fplane(b,p)[y*FSTRIDE+x]=v; }

// ---- zigzag_sub_4x4{_frame,_field} / zigzag_sub_4x4ac_* / zigzag_sub_8x8_*
//      (common/dct.c: ZIGZAG4/8 macros + COPY4x4/COPY8x8), strides adapted.
static int sub4(Buf&b,int kind,int plane,int bx,int by,int coeffIdx,bool acOnly,int fld,int&dcOut){
  int32_t* level=(int32_t*)&b.coeff[coeffIdx*16];
  int res[16]; int nz=0;
  for(int y=0;y<4;y++) for(int x=0;x<4;x++) res[y*4+x]=srcPix(b,kind,plane,bx+x,by+y)-fpix(b,plane,bx+x,by+y);
  dcOut=res[0];
  for(int i=0;i<16;i++){ int idx=scan4(i,fld); int x=idx/4,y=idx%4; int v=res[y*4+x];
    if(i==0&&acOnly) v=0; else nz|=v; level[i]=v; }
  for(int y=0;y<4;y++) for(int x=0;x<4;x++) setfpix(b,plane,bx+x,by+y,srcPix(b,kind,plane,bx+x,by+y));
  return nz!=0;
}
static int sub8(Buf&b,int kind,int plane,int bx,int by,int coeffIdx,int fld){
  int32_t* level=(int32_t*)&b.coeff[coeffIdx*64];
  int res[64]; int nz=0;
  for(int y=0;y<8;y++) for(int x=0;x<8;x++) res[y*8+x]=srcPix(b,kind,plane,bx+x,by+y)-fpix(b,plane,bx+x,by+y);
  for(int i=0;i<64;i++){ int idx=scan8s(i,fld); int x=idx/8,y=idx%8; int v=res[y*8+x]; nz|=v; level[i]=v; }
  for(int y=0;y<8;y++) for(int x=0;x<8;x++) setfpix(b,plane,bx+x,by+y,srcPix(b,kind,plane,bx+x,by+y));
  return nz!=0;
}
static void store8nnz(Buf&b,int p,int idx8,int nz){ int s=scan8_[p*16+idx8*4];
  b.out[s]=b.out[s+1]=b.out[s+8]=b.out[s+9]=(uint32_t)nz; } // STORE_8x8_NNZ (M16 x0,x8)
static int array_non_zero(const int32_t*v,int n){ for(int i=0;i<n;i++) if(v[i]) return 1; return 0; }
static int clip255(int v){ return v<0?0:v>255?255:v; }

// ---- predictors: bodies transcribed from common/predict.c ----
static void predict_16x16_dc(Buf&b,int p){ int32_t*src=fplane(b,p); int dc=0;
  for(int i=0;i<16;i++){ dc+=src[-1+i*FSTRIDE]; dc+=src[i-FSTRIDE]; }
  int v=(dc+16)>>5; for(int y=0;y<16;y++) for(int x=0;x<16;x++) src[y*FSTRIDE+x]=v; }
static void predict_16x16_dc_left(Buf&b,int p){ int32_t*src=fplane(b,p); int dc=0;
  for(int i=0;i<16;i++) dc+=src[-1+i*FSTRIDE]; int v=(dc+8)>>4;
  for(int y=0;y<16;y++) for(int x=0;x<16;x++) src[y*FSTRIDE+x]=v; }
static void predict_16x16_dc_top(Buf&b,int p){ int32_t*src=fplane(b,p); int dc=0;
  for(int i=0;i<16;i++) dc+=src[i-FSTRIDE]; int v=(dc+8)>>4;
  for(int y=0;y<16;y++) for(int x=0;x<16;x++) src[y*FSTRIDE+x]=v; }
static void predict_16x16_p(Buf&b,int p){ int32_t*src=fplane(b,p); int H=0,V=0;
  for(int i=0;i<=7;i++){ H+=(i+1)*(src[8+i-FSTRIDE]-src[6-i-FSTRIDE]);
                         V+=(i+1)*(src[-1+(8+i)*FSTRIDE]-src[-1+(6-i)*FSTRIDE]); }
  int a=16*(src[-1+15*FSTRIDE]+src[15-FSTRIDE]); int bb=(5*H+32)>>6; int c=(5*V+32)>>6;
  int i00=a-bb*7-c*7+16;
  for(int y=0;y<16;y++){ int pix=i00; for(int x=0;x<16;x++){ src[x]=clip255(pix>>5); pix+=bb; } src+=FSTRIDE; i00+=c; } }
static void pred16(Buf&b,int p,int mode){
  if(mode==2) predict_16x16_dc(b,p);
  else if(mode==4) predict_16x16_dc_left(b,p);
  else if(mode==5) predict_16x16_dc_top(b,p);
  else if(mode==6){ for(int y=0;y<16;y++) for(int x=0;x<16;x++) setfpix(b,p,x,y,128); }
  else if(mode==3) predict_16x16_p(b,p);
  else if(mode==0){ for(int y=0;y<16;y++) for(int x=0;x<16;x++) setfpix(b,p,x,y,fpix(b,p,x,-1)); }
  else { for(int y=0;y<16;y++) for(int x=0;x<16;x++) setfpix(b,p,x,y,fpix(b,p,-1,y)); } }
// x264_predict_lossless_16x16 (macroblock.c)
static void predict_lossless_16x16(Buf&b,int p,int mode){
  if(mode==0){ for(int y=0;y<16;y++) for(int x=0;x<16;x++) setfpix(b,p,x,y, y==0?fpix(b,p,x,-1):srcCoord(b,x,y-1)); }
  else if(mode==1){ for(int y=0;y<16;y++) for(int x=0;x<16;x++) setfpix(b,p,x,y, x==0?fpix(b,p,-1,y):srcCoord(b,x-1,y)); }
  else pred16(b,p,mode); }
// chroma 8x8 / 8x16 predictors (predict.c)
static void predChroma420dc(int32_t*src){
  int s0=0,s1=0,s2=0,s3=0;
  for(int i=0;i<4;i++){ s0+=src[i-FSTRIDE]; s1+=src[i+4-FSTRIDE]; s2+=src[-1+i*FSTRIDE]; s3+=src[-1+(i+4)*FSTRIDE]; }
  int dc0=(s0+s2+4)>>3, dc1=(s1+2)>>2, dc2=(s3+2)>>2, dc3=(s1+s3+4)>>3;
  for(int y=0;y<4;y++){ for(int x=0;x<4;x++) src[x]=dc0; for(int x=0;x<4;x++) src[4+x]=dc1; src+=FSTRIDE; }
  for(int y=0;y<4;y++){ for(int x=0;x<4;x++) src[x]=dc2; for(int x=0;x<4;x++) src[4+x]=dc3; src+=FSTRIDE; } }
static void predChroma422dc(int32_t*src){
  int s0=0,s1=0,s2=0,s3=0,s4=0,s5=0;
  for(int i=0;i<4;i++){ s0+=src[i-FSTRIDE]; s1+=src[i+4-FSTRIDE]; s2+=src[-1+i*FSTRIDE];
    s3+=src[-1+(i+4)*FSTRIDE]; s4+=src[-1+(i+8)*FSTRIDE]; s5+=src[-1+(i+12)*FSTRIDE]; }
  int dc[8]={(s0+s2+4)>>3,(s1+2)>>2,(s3+2)>>2,(s1+s3+4)>>3,(s4+2)>>2,(s1+s4+4)>>3,(s5+2)>>2,(s1+s5+4)>>3};
  for(int y=0;y<16;y++){ int v=dc[(y/4)*2]; for(int x=0;x<4;x++) src[x]=v; v=dc[(y/4)*2+1]; for(int x=0;x<4;x++) src[4+x]=v; src+=FSTRIDE; } }
static void predChromaPlane(int32_t*src,int h){
  int H=0,V=0;
  for(int i=0;i<4;i++) H+=(i+1)*(src[4+i-FSTRIDE]-src[2-i-FSTRIDE]);
  if(h==8){ for(int i=0;i<4;i++) V+=(i+1)*(src[-1+(i+4)*FSTRIDE]-src[-1+(2-i)*FSTRIDE]); }
  else { for(int i=0;i<8;i++) V+=(i+1)*(src[-1+(i+8)*FSTRIDE]-src[-1+(6-i)*FSTRIDE]); }
  int a=16*(src[-1+(h-1)*FSTRIDE]+src[7-FSTRIDE]);
  int bb=(17*H+16)>>5; int c=h==16?(5*V+32)>>6:(17*V+16)>>5;
  int i00=a-3*bb-(h/2-1)*c+16;
  for(int y=0;y<h;y++){ int pix=i00; for(int x=0;x<8;x++){ src[x]=clip255(pix>>5); pix+=bb; } src+=FSTRIDE; i00+=c; } }
static void predChroma(Buf&b,int ch,int mode,int h){
  int32_t*src=fplane(b,1+ch);
  if(mode==6){ for(int y=0;y<h;y++) for(int x=0;x<8;x++) src[y*FSTRIDE+x]=128; }
  else if(mode==4){ for(int y=0;y<h;y++){ int band=y/4,dc=0; for(int i=0;i<4;i++) dc+=src[(band*4+i)*FSTRIDE-1];
      int v=(dc+2)>>2; for(int x=0;x<8;x++) src[y*FSTRIDE+x]=v; } }
  else if(mode==5){ for(int y=0;y<h;y++) for(int x=0;x<8;x++){ int band=x/4,dc=0;
      for(int i=0;i<4;i++) dc+=src[band*4+i-FSTRIDE]; src[y*FSTRIDE+x]=(dc+2)>>2; } }
  else if(mode==0){ if(h==16) predChroma422dc(src); else predChroma420dc(src); }
  else if(mode==3) predChromaPlane(src,h);
  else if(mode==2){ for(int y=0;y<h;y++) for(int x=0;x<8;x++) src[y*FSTRIDE+x]=src[x-FSTRIDE]; }
  else { for(int y=0;y<h;y++){ int v=src[-1]; for(int x=0;x<8;x++) src[x]=v; src+=FSTRIDE; } } }
// x264_predict_lossless_chroma (macroblock.c)
static void predict_lossless_chroma(Buf&b,int ch,int mode,int h){
  if(mode==2){ for(int y=0;y<h;y++) for(int x=0;x<8;x++) setfpix(b,1+ch,x,y, y==0?fpix(b,1+ch,x,-1):srcPix(b,1,ch,x,y-1)); }
  else if(mode==1){ for(int y=0;y<h;y++) for(int x=0;x<8;x++) setfpix(b,1+ch,x,y, x==0?fpix(b,1+ch,-1,y):srcPix(b,1,ch,x-1,y)); }
  else predChroma(b,ch,mode,h); }

struct Push { uint32_t op,mode,c422,field,idx,aux,aux2,trellis; };
static void refOp(Buf&b,const Push&P){
  int fld=(int)P.field;
  b.out[131]=0; b.out[132]=0; // trellis/decimate selection: lossless wins
  if(P.op==0){ // mb_encode_i16x16 lossless, p=0
    predict_lossless_16x16(b,0,(int)P.mode);
    int32_t dct_dc4x4[16]; int block_cbp=0;
    for(int i=0;i<16;i++){ int bx,by; blkXY(i,bx,by); int dc;
      int nz=sub4(b,0,0,bx*4,by*4,i,true,fld,dc);
      dct_dc4x4[yx1d[i]]=dc; b.out[scan8_[i]]=(uint32_t)nz; block_cbp|=nz; }
    b.out[128]=(uint32_t)(block_cbp*0xf);
    b.out[scan8_[48]]=(uint32_t)array_non_zero(dct_dc4x4,16);
    int32_t*level=(int32_t*)&b.coeff[512];
    for(int i=0;i<16;i++) level[i]=dct_dc4x4[scan4(i,fld)];
  } else if(P.op==1){ // mb_encode_chroma_internal lossless
    int c422=(int)P.c422, count=c422?8:4, h=c422?16:8;
    int zidx[8]={16,18,32,34,24,26,40,42};
    for(int k=0;k<4+c422*4;k++){ int s=scan8_[zidx[k]]; b.out[s]=0; b.out[s+1]=0; }
    b.out[129]=0; int base=0;
    static const uint8_t scan422[8]={0,2,1,5,3,6,4,7};
    for(int ch=0;ch<2;ch++){
      if(P.aux) predict_lossless_chroma(b,ch,(int)P.mode,h);
      int32_t dcarr[8]={0};
      for(int i=0;i<count;i++){ int bx=4*(i&1), by=4*(i>>1); int slot=i+(c422?(i&4):0); int dc;
        int nz=sub4(b,1,1+ch,bx,by,34+slot+ch*16,true,fld,dc);
        dcarr[c422?scan422[i]:i]=dc; b.out[scan8_[16+slot+ch*16]]=(uint32_t)nz; base|=nz; }
      for(int i=0;i<count;i++) ((int32_t*)&b.coeff[528+ch*8])[i]=dcarr[i];
      int nzdc=array_non_zero(dcarr,count);
      b.out[scan8_[49+ch]]=(uint32_t)nzdc; (void)nzdc;
    }
    int dcAny=(int)b.out[scan8_[49]]|(int)b.out[scan8_[50]];
    b.out[129]=(uint32_t)(base+(dcAny|base));
  } else if(P.op==2){ // inter lossless 4x4
    b.out[scan8_[48]]=0; b.out[128]=0; int cbp=0;
    for(int i=0;i<16;i++){ int bx,by; blkXY(i,bx,by); int dc;
      int nz=sub4(b,0,0,bx*4,by*4,i,false,fld,dc);
      b.out[scan8_[i]]=(uint32_t)nz; cbp|=(nz<<(i>>2)); }
    b.out[128]=(uint32_t)cbp;
  } else if(P.op==3){ // inter lossless 8x8
    b.out[scan8_[48]]=0; b.out[128]=0; int cbp=0;
    for(int i8=0;i8<4;i8++){ int nz=sub8(b,0,0,8*(i8&1),8*(i8>>1),4+i8,fld);
      store8nnz(b,0,i8,nz); cbp|=(nz<<i8); }
    b.out[128]=(uint32_t)cbp;
  } else if(P.op==4){ // x264_mb_encode_i4x4 lossless single block
    int idx=(int)P.idx, bx,by; blkXY(idx,bx,by); bx*=4; by*=4;
    if(P.mode==0){ for(int y=0;y<4;y++) for(int x=0;x<4;x++)
        setfpix(b,0,bx+x,by+y, y==0?fpix(b,0,bx+x,by-1):srcCoord(b,bx+x,by+y-1)); }
    else if(P.mode==1){ for(int y=0;y<4;y++) for(int x=0;x<4;x++)
        setfpix(b,0,bx+x,by+y, x==0?fpix(b,0,bx-1,by+y):srcCoord(b,bx+x-1,by+y)); }
    int dc; int nz=sub4(b,0,0,bx,by,idx,false,fld,dc);
    b.out[scan8_[idx]]=(uint32_t)nz; b.out[128]|=(uint32_t)(nz<<(idx>>2));
  } else if(P.op==5){ // x264_mb_encode_i8x8 lossless single block, supplied pred
    int idx=(int)P.idx; int nz=sub8(b,0,0,8*(idx&1),8*(idx>>1),4+idx,fld);
    store8nnz(b,0,idx,nz); b.out[128]|=(uint32_t)(nz<<idx);
  } else if(P.op==6){ // macroblock_encode_p8x8_internal lossless
    int i8=(int)P.idx, x=i8&1, y=i8>>1; int planes=(int)P.aux2+1;
    bool is444=P.c422==2; int c422=(P.c422==1)?1:0;
    b.out[128]&=~(1u<<i8);
    for(int p=0;p<planes;p++){ int kind=is444?2:0; int nnz8=0;
      if(P.aux){ nnz8=sub8(b,kind,p,8*x,8*y,4+i8+(is444?p*4:0),fld); store8nnz(b,p,i8,nnz8); }
      else for(int i4=i8*4;i4<i8*4+4;i4++){ int bx,by; blkXY(i4,bx,by); int dc;
        int nz=sub4(b,kind,p,bx*4,by*4,p*16+i4,false,fld,dc);
        b.out[scan8_[p*16+i4]]=(uint32_t)nz; nnz8|=nz; }
      b.out[128]|=(uint32_t)(nnz8<<i8); }
    if(!is444&&planes==1){
      for(int ch=0;ch<2;ch++) for(int i4x4=0;i4x4<=c422;i4x4++){
        int offset=c422?8*y+2*i4x4+x:i8; int dc;
        int nz=sub4(b,1,1+ch,4*x,(c422?8:4)*y+4*i4x4,34+offset+ch*16,true,fld,dc);
        b.out[scan8_[16+offset+ch*16]]=(uint32_t)nz; }
      b.out[129]=0x02;
    }
  } else if(P.op==7){ // macroblock_encode_p4x4_internal lossless
    int idx=(int)P.idx, bx,by; blkXY(idx,bx,by); bool is444=P.c422==2;
    int planes=(int)P.aux2+1;
    for(int p=0;p<planes;p++){ int dc;
      int nz=sub4(b,is444?2:0,p,bx*4,by*4,p*16+idx,false,fld,dc);
      b.out[scan8_[p*16+idx]]=(uint32_t)nz; }
  } else if(P.op==8){ // I_PCM branch
    int planes=(int)P.aux+1; b.out[128]=0;
    for(int p=0;p<planes;p++) b.out[scan8_[48+p]]=0;
    bool is444=P.c422==2;
    for(int p=0;p<planes;p++){ int kind=is444?2:0;
      for(int y=0;y<16;y++) for(int x=0;x<16;x++) setfpix(b,p,x,y,srcPix(b,kind,p,x,y)); }
    if(P.aux2&&!is444){ int h=P.c422?16:8;
      for(int ch=0;ch<2;ch++) for(int y=0;y<h;y++) for(int x=0;x<8;x++)
        setfpix(b,1+ch,x,y,srcPix(b,1,ch,x,y)); }
  }
}

// ---- fixtures ----
static void fillPattern(Buf&b,int pat,std::mt19937&rng){
  auto rnd=[&](){ return (int)(rng()&255); };
  // margins of every fdec plane: random neighbours
  for(int p=0;p<3;p++){ int32_t*pl=fplane(b,p);
    for(int i=-FSTRIDE;i<FPLANE-FORIGIN;i++) pl[i]=rnd(); }
  int lumaSrc[256], lumaPred[256], chSrc[2][128], chPred[2][128];
  for(int i=0;i<256;i++){ lumaSrc[i]=rnd(); lumaPred[i]=rnd(); }
  for(int c=0;c<2;c++) for(int i=0;i<128;i++){ chSrc[c][i]=rnd(); chPred[c][i]=rnd(); }
  int*LS=lumaSrc; int*LP=lumaPred;
  if(pat==1){ for(int i=0;i<256;i++) LP[i]=LS[i]; for(int c=0;c<2;c++) for(int i=0;i<128;i++) chPred[c][i]=chSrc[c][i]; }
  else if(pat==2){ for(int i=0;i<256;i++){LS[i]=0;LP[i]=255;} for(int c=0;c<2;c++) for(int i=0;i<128;i++){chSrc[c][i]=0;chPred[c][i]=255;} }
  else if(pat==3){ for(int i=0;i<256;i++){LS[i]=255;LP[i]=0;} for(int c=0;c<2;c++) for(int i=0;i<128;i++){chSrc[c][i]=255;chPred[c][i]=0;} }
  else if(pat==4){ for(int i=0;i<256;i++){LS[i]=0;LP[i]=0;} for(int c=0;c<2;c++) for(int i=0;i<128;i++){chSrc[c][i]=0;chPred[c][i]=0;}
    LS[7*16+5]=255; chSrc[0][3*8+2]=255; chSrc[1][0]=255; }
  else if(pat==5){ for(int i=0;i<256;i++){LS[i]=42;LP[i]=42;} for(int c=0;c<2;c++) for(int i=0;i<128;i++){chSrc[c][i]=42;chPred[c][i]=42;} }
  else if(pat==6){ for(int i=0;i<256;i++) LP[i]=LS[i]; for(int c=0;c<2;c++) for(int i=0;i<128;i++) chPred[c][i]=chSrc[c][i];
    LP[0]=(LS[0]+1)&255; chPred[0][0]=(chSrc[0][0]+1)&255; chPred[1][0]=(chSrc[1][0]+1)&255; }
  else if(pat==7){ for(int i=0;i<256;i++) LP[i]=LS[i]; for(int c=0;c<2;c++) for(int i=0;i<128;i++) chPred[c][i]=chSrc[c][i];
    LP[1]=(LS[1]+7)&255; chPred[0][1]=(chSrc[0][1]+7)&255; }
  for(int y=0;y<16;y++) for(int x=0;x<16;x++){ b.src[y*16+x]=(uint32_t)LS[y*16+x]; setfpix(b,0,x,y,LP[y*16+x]); }
  for(int c=0;c<2;c++) for(int y=0;y<16;y++) for(int x=0;x<8;x++){
      b.src[256+c*128+y*8+x]=(uint32_t)chSrc[c][y*8+x]; setfpix(b,1+c,x,y,chPred[c][y*8+x]); }
  // 444 planes reuse src[256..] as compact16 planes 1,2: mirror luma pattern there
  for(int i=0;i<256;i++){ b.src[256+i]=(uint32_t)LS[i]; b.src[512+i]=(uint32_t)chSrc[0][i%128]; }
  // careful: 512 area is also extra-top; restore extras after
  for(int i=0;i<16;i++){ b.src[512+i]=(uint32_t)rnd(); b.src[528+i]=(uint32_t)rnd(); }
  for(int p=1;p<3;p++) for(int y=0;y<16;y++) for(int x=0;x<16;x++)
      setfpix(b,p,x,y, (int)(b.src[p*256+y*16+x]&255));
  // re-apply chroma supplied predictions (420/422 views) over plane1/2 areas:
  for(int c=0;c<2;c++) for(int y=0;y<16;y++) for(int x=0;x<8;x++) setfpix(b,1+c,x,y,chPred[c][y*8+x]);
}

int main(int argc,char**argv){
  if(argc!=2){ std::fprintf(stderr,"usage: %s <macroblock_lossless.spv>\n",argv[0]); return 2; }
  struct Case { Push p; int pat; };
  std::vector<Case> cases;
  auto add=[&](Push p,int pat){ cases.push_back({p,pat}); };
  uint32_t seed=0xC0FFEE;
  // op0 I16: modes 0..6 x field x patterns
  for(uint32_t m=0;m<7;m++) for(uint32_t f=0;f<2;f++) for(int pat=0;pat<8;pat++)
    add({0,m,0,f,0,0,0,(uint32_t)(pat&1)},pat);
  // op1 chroma: modes x 422 x field x intra x patterns(subset)
  for(uint32_t m=0;m<7;m++) for(uint32_t c=0;c<2;c++) for(uint32_t f=0;f<2;f++)
    for(uint32_t intra=0;intra<2;intra++) for(int pat:{0,1,2,4,6})
      add({1,m,c,f,0,intra,0,(uint32_t)((pat+ (int)m)&1)},pat);
  // op2 inter4, op3 inter8
  for(int pat=0;pat<8;pat++) for(uint32_t f=0;f<2;f++){ add({2,0,0,f,0,0,0,(uint32_t)(pat&1)},pat); add({3,0,0,f,0,0,0,(uint32_t)(pat&1)},pat); }
  // op4 intra i4x4: V/H/DC all blocks x pats; angular supplied modes on 3 blocks
  for(uint32_t idx=0;idx<16;idx++) for(uint32_t m:{0u,1u,2u}) for(int pat:{0,1,3,6})
    add({4,m,0,idx&1,idx,0,0,0},pat);
  for(uint32_t idx:{0u,5u,15u}) for(uint32_t m=3;m<9;m++) for(int pat:{0,4})
    add({4,m,0,(idx+m)&1,idx,0,0,0},pat);
  // op5 intra i8x8 supplied
  for(uint32_t idx=0;idx<4;idx++) for(uint32_t f=0;f<2;f++) for(int pat:{0,1,2,4,6})
    add({5,0,0,f,idx,0,0,0},pat);
  // op6 p8x8: 420/422 and 444
  for(uint32_t idx=0;idx<4;idx++) for(uint32_t tr=0;tr<2;tr++) for(uint32_t c=0;c<2;c++)
    for(uint32_t f=0;f<2;f++) for(int pat:{0,2,6}) add({6,0,c,f,idx,tr,0,0},pat);
  for(uint32_t idx=0;idx<4;idx++) for(uint32_t tr=0;tr<2;tr++) for(int pat:{0,1})
    add({6,0,2,idx&1,idx,tr,2,0},pat);
  // op7 p4x4
  for(uint32_t idx=0;idx<16;idx++) for(int pat:{0,2,6}) add({7,0,0,idx&1,idx,0,0,0},pat);
  for(uint32_t idx=0;idx<4;idx++) for(int pat:{0,1,3}) add({7,0,2,idx&1,idx,0,2,0},pat);
  // op8 PCM: (planes,chroma,c422)
  for(int pat:{0,2,4}){
    add({8,0,0,0,0,0,0,0},pat);            // plane_count1, no chroma
    add({8,0,0,0,0,0,1,0},pat);            // 1 plane + 420 chroma
    add({8,0,1,0,0,0,1,0},pat);            // 1 plane + 422 chroma
    add({8,0,2,0,0,2,0,0},pat);            // 444, 3 planes
  }

  byteexact::Gpu gpu;
  long total=0, fails=0; long perOp[9]={0};
  for(auto&cs:cases){
    Buf base; base.src.assign(SRC_SZ,0); base.fdec.assign(FDEC_SZ,0);
    base.coeff.assign(COEFF_SZ,0); base.out.assign(OUT_SZ,0);
    std::mt19937 rng(seed + (uint32_t)(total*2654435761u));
    fillPattern(base,cs.pat,rng);
    for(int i=0;i<COEFF_SZ;i++) base.coeff[i]=0x7E7E0000u+(uint32_t)i;
    for(int i=0;i<OUT_SZ;i++) base.out[i]=0xABCDEF00u|(uint32_t)i;
    // initial cbp preset: p8x8 keeps other bits; i4/i8 lossless do |=
    if(cs.p.op==6) base.out[128]=0xFu;
    if(cs.p.op==4||cs.p.op==5) base.out[128]=0u;
    Buf expect=base; refOp(expect,cs.p);
    std::vector<std::vector<uint32_t>> bufs{base.src,base.fdec,base.coeff,base.out};
    std::vector<uint32_t> pushv{cs.p.op,cs.p.mode,cs.p.c422,cs.p.field,cs.p.idx,cs.p.aux,cs.p.aux2,cs.p.trellis};
    try { gpu.run(argv[1],bufs,pushv,1); }
    catch(const std::exception&e){
      // one transient retry (shared GPU, per campaign rules)
      gpu.run(argv[1],bufs,pushv,1);
    }
    const char*names[4]={"src","fdec","coeff","out"};
    const std::vector<uint32_t>*got[4]={&bufs[0],&bufs[1],&bufs[2],&bufs[3]};
    const std::vector<uint32_t>*expArr[4]={&expect.src,&expect.fdec,&expect.coeff,&expect.out};
    for(int bi=0;bi<4;bi++){
      if(*got[bi]!=*expArr[bi]){
        fails++;
        if(fails<=8){ for(size_t i=0;i<got[bi]->size();i++) if((*got[bi])[i]!=(*expArr[bi])[i]){
          std::fprintf(stderr,"FAIL case %ld op=%u mode=%u c422=%u field=%u idx=%u aux=%u aux2=%u pat=%d buf=%s word=%zu got=%u exp=%u\n",
            total,cs.p.op,cs.p.mode,cs.p.c422,cs.p.field,cs.p.idx,cs.p.aux,cs.p.aux2,cs.pat,names[bi],i,(*got[bi])[i],(*expArr[bi])[i]); break; } }
      }
    }
    perOp[cs.p.op]++; total++;
  }
  std::printf("macroblock_lossless: %ld cases, %ld mismatching buffers\n",total,fails);
  std::printf("per-op: i16=%ld chroma=%ld inter4=%ld inter8=%ld i4=%ld i8=%ld p8x8=%ld p4x4=%ld pcm=%ld\n",
    perOp[0],perOp[1],perOp[2],perOp[3],perOp[4],perOp[5],perOp[6],perOp[7],perOp[8]);
  return fails?1:0;
}

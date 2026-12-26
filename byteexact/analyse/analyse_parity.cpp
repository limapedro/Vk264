// Byte-exact parity driver for byteexact/analyse/analyse.comp.
// C reference: cost tables (init_costs/x264_analyse_init_costs, analyse.c:143-202)
// and the mode-decision arithmetic subset documented in README.md, transcribed
// from x264-vulkan/encoder/analyse.c with the same order/ties. Candidate SATD /
// RD costs are fixture inputs (produced upstream by pixf/predict/me/rd_cost_*,
// which are other units); this driver verifies everything analyse.c does with
// them: lambda*bits costs, thresholds, COPY2_IF_LT selection, aggregation.
#include "../harness/parity_harness.hpp"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

using std::int32_t;
static const int COST_MAX = (1 << 28);
static const int MB_LEFT = 1, MB_TOP = 2, MB_TOPRIGHT = 4, MB_TOPLEFT = 8;
static const int LAMBDA_TAB[82]={1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,2,2,2,2,3,3,3,4,4,4,5,6,6,7,8,9,10,11,13,14,16,18,20,23,25,29,32,36,40,45,51,57,64,72,81,91,102,114,128,144,161,181,203,228,256,287,323,362,406,456,512,575,645,724,813,912,1024,1149,1290,1448,1625,1825,2048,2299,2580,2896};
static const int LAMBDA2_TAB[82]={14,18,22,28,36,45,57,72,91,115,145,182,230,290,365,460,580,731,921,1161,1462,1843,2322,2925,3686,4644,5851,7372,9289,11703,14745,18578,23407,29491,37156,46814,58982,74313,93628,117964,148626,187257,235929,297252,374514,471859,594505,749029,943718,1189010,1498059,1887436,2378021,2996119,3774873,4756042,5992238,7549747,9512085,11984476,15099494,19024170,23968953,30198988,38048341,47937906,60397977,76096683,95875813,120795955,134217727,134217727,134217727,134217727,134217727,134217727,134217727,134217727,134217727,134217727,134217727,134217727};
static const int CHROMA_OFF_TAB[37]={16,20,25,32,40,50,64,80,101,128,161,203,256,322,406,512,645,812,1024,1290,1625,2048,2580,3250,4096,5160,6501,8192,10321,13003,16384,20642,26007,32768,41285,52015,65535};
// mode-available tables (analyse.c:476-528); 4x4 mode numbers
static const int8_t T16[5][5] = {{6,-1,-1,-1,-1},{4,1,-1,-1,-1},{5,0,-1,-1,-1},{0,1,2,-1,-1},{0,1,2,3,-1}};
static const int8_t TCH[5][5] = {{6,-1,-1,-1,-1},{4,1,-1,-1,-1},{5,2,-1,-1,-1},{2,1,0,-1,-1},{2,1,0,3,-1}};
static const int8_t T8[2][5][10] = {
 {{2,-1,-1,-1,-1,-1,-1,-1,-1,-1},{9,1,8,-1,-1,-1,-1,-1,-1,-1},{10,0,3,7,-1,-1,-1,-1,-1,-1},{2,1,0,3,7,8,-1,-1,-1,-1},{2,1,0,3,4,5,6,7,8,-1}},
 {{2,-1,-1,-1,-1,-1,-1,-1,-1,-1},{9,1,8,-1,-1,-1,-1,-1,-1,-1},{-1,-1,-1,-1,-1,-1,-1,-1,-1,-1},{1,8,-1,-1,-1,-1,-1,-1,-1,-1},{1,6,8,-1,-1,-1,-1,-1,-1,-1}}};
static const int8_t T4[2][5][10] = {
 {{2,-1,-1,-1,-1,-1,-1,-1,-1,-1},{9,1,8,-1,-1,-1,-1,-1,-1,-1},{10,0,3,7,-1,-1,-1,-1,-1,-1},{2,1,0,3,7,8,-1,-1,-1,-1},{2,1,0,3,4,5,6,7,8,-1}},
 {{2,-1,-1,-1,-1,-1,-1,-1,-1,-1},{9,1,8,-1,-1,-1,-1,-1,-1,-1},{10,0,-1,-1,-1,-1,-1,-1,-1,-1},{2,1,0,8,-1,-1,-1,-1,-1,-1},{2,1,0,4,5,8,-1,-1,-1,-1}}};
static int availIdx(int n){ int i=n&(MB_TOP|MB_LEFT|MB_TOPLEFT); return (i==(MB_TOP|MB_LEFT|MB_TOPLEFT))?4:(i&(MB_TOP|MB_LEFT)); }
static const int FIX16[7]={0,1,2,3,2,2,2}, FIXCH[7]={0,1,2,3,0,0,0};
static const int FIX4T[13]={-1,0,1,2,3,4,5,6,7,8,2,2,2};
static int fix4(int m){ return FIX4T[m+1]; }
static int ueSize(int v){ int n=v+1,s=1; while(n>1){n>>=1;s+=2;} return s; } // x264_ue_size_tab
static int bsTe(int x,int v){ return x==1?1:ueSize(v); }
static const uint8_t BCOST[19]={9,9,9,9,0,0,0,1,3,7,7,7,3,7,7,7,5,9,0};
static const uint8_t B16COST[17]={0,0,0,0,0,0,0,0,5,7,7,7,5,7,9,9,9};
enum { I_4x4=0,I_8x8=1,I_16x16=2,I_PCM=3,P_L0=4,P_8x8=5,B_DIRECT=7,B_L0_L0=8,B_L1_L1=12,B_BI_BI=16,B_8x8=17,B_SKIP=18 };
enum { D_L0_4x4=0,D_L0_8x4=1,D_L0_4x8=2,D_L0_8x8=3,D_L1_8x8=7,D_BI_8x8=11,D_8x8p=13,D_16x8p=14,D_8x16p=15,D_16x16p=16 };
enum { SLP=0,SLB=1,SLI=2 };
enum { F_FAST=1,F_AVOID=2,F_LOSSLESS=4,F_AVC=8,F_PSYRD=16,F_I8F=32,F_I4F=64,F_PSUB16=128,F_PSUB8=256,F_BSUB16=512,F_CHROME=1024,F_DIRAV=2048,F_BPSY=4096,F_TRD=8192 };

// offsets (mirror analyse.comp)
enum { IN_QP=0,IN_FLAGS=1,IN_SUBPEL=2,IN_SLICE=3,IN_EFFCQP=4,IN_NEIGH=5,IN_NEIGH8=6,IN_NEIGH4=10,IN_PRED8=26,IN_PRED4=30,
 IN_S16=46,IN_U=50,IN_V=57,IN_S8=64,IN_S4=112,IN_P_ME16=304,IN_P_C8=305,IN_P_ME8C=306,IN_P_ME8CMV=310,IN_P_ME8REF=314,
 IN_P_C4x4=318,IN_P_C8x4=322,IN_P_C4x8=326,IN_P_CMV4MID=330,IN_P_C16x8=334,IN_P_C8x16=335,IN_P_SATD8=336,
 IN_B_L0=340,IN_B_L1=341,IN_B_BI=342,IN_B_DIR=343,IN_B_C8BI=344,IN_B_SATD8=345,IN_B_L0CMV=357,IN_B_L0REF=361,
 IN_B_L1CMV=365,IN_B_L1REF=369,IN_B_C16x8BI=373,IN_B_C8x16BI=374,IN_B_T16x8=375,IN_B_T8x16=376,
 IN_PRD16EX=377,IN_PRD16=378,IN_PRD16x8=379,IN_PRD8x16=380,IN_PRD8x8=381,IN_SUBRD=382,
 IN_BRD_DIR=398,IN_BRD_L0=399,IN_BRD_L1=400,IN_BRD_BI=401,IN_BRD_8BI=402,IN_BRD_16BI=403,IN_BRD_8x16BI=404,
 IN_BRD_EX=405,IN_TRD8=412,IN_BSKIP_SSD=413 };
enum { O_LAMBDA=0,O_LAMBDA2=1,O_CHOFF=2,O_MBRD=3,O_EARLY=4,O_PCM=5,O_S16=6,O_P16=7,O_D16=8,O_SCH=12,O_PCH=13,O_DCH=14,
 O_S8=21,O_P8=22,O_D8=26,O_S4=90,O_P4=91,O_D4=107,O_I8COST=299,O_I8DONE=300,O_I4DONE=301,O_EARLY16=302,O_EARLY8=303,
 O_PT=304,O_PPART=305,O_PCOST=306,O_PC8A=307,O_PSUB=308,O_PEST16=312,O_PEST8=313,O_PEVAL16=314,O_PEVAL8=315,
 O_BT=316,O_BPART=317,O_BCOST=318,O_BE16_0=319,O_BE16_1=320,O_BE8_0=321,O_BE8_1=322,O_BTRY=323,O_BEVAL16=324,O_BEVAL8=325,
 O_BP16=326,O_BP8=328,O_PRDTHR=330,O_PRD16=331,O_PRD16x8=332,O_PRD8x16=333,O_PRD8x8=334,O_PSUBRD=335,O_PSUBBC=339,O_PSUBCH=343,
 O_BRDTHR=347,O_BRD=348,O_PRET=355,O_PREP=356,O_PREC=357,O_TRAP=358,O_TRS=359,O_TRC=360,O_BSKIP=361,O_FINT=362,O_FINP=363,O_FINC=364 };
static const int IN_STRIDE=420, OUT_STRIDE=368;
static const int IR_IN_STRIDE=12, IR_OUT_STRIDE=8;
static const int IR_QP=0,IR_SUBPEL=1,IR_FLAGS=2,IR_SATD16=3,IR_SATD4=4;
static const int IR_SATD8=5,IR_RD16=6,IR_RD4=7,IR_RD8=8,IR_THRESH=9,IR_EARLY=10;
static const int IR_O_RD16=0,IR_O_RD4=1,IR_O_RD8=2,IR_O_TYPE=3;
static const int IR_O_COST=4,IR_O_PCM=5,IR_O_THRESH=6,IR_O_MBRD=7;

#define IMIN(a,b) ((a)<(b)?(a):(b))

static void refDecision(const int32_t* in, int32_t* out){
    for(int i=0;i<OUT_STRIDE;i++) out[i]=0;
    int qp=in[IN_QP], flags=in[IN_FLAGS], subpel=in[IN_SUBPEL], slice=in[IN_SLICE], effCqp=in[IN_EFFCQP], neigh=in[IN_NEIGH];
    bool fast=flags&F_FAST, avoid=flags&F_AVOID, lossless=flags&F_LOSSLESS, psy=flags&F_BPSY, psyRd=flags&F_PSYRD, chrome=flags&F_CHROME;
    int lambda=LAMBDA_TAB[qp], lambda2=LAMBDA2_TAB[qp];
    int coff = psy? CHROMA_OFF_TAB[IMIN(qp-effCqp+12,36)] : 256;
    out[O_LAMBDA]=lambda; out[O_LAMBDA2]=lambda2; out[O_CHOFF]=coff;
    int subme=subpel-(slice==SLB?1:0);
    int mbrd=(subme>=6)+(subme>=8)+(subpel>=10), early=subpel<11;
    out[O_MBRD]=mbrd; out[O_EARLY]=early;
    uint64_t pcmc=((uint64_t)3088*lambda2+128)>>8;
    int satdPcm = (!(flags&F_AVC)&&!(flags&F_PSYRD)&&mbrd&&pcmc<COST_MAX)?(int)pcmc:COST_MAX;
    out[O_PCM]=satdPcm;
    // P SATD selection
    int pType=P_L0,pPart=D_16x16p,pCost=in[IN_P_ME16],pCost8A=in[IN_P_C8];
    int pSub[4]={3,3,3,3}, pEst16=-1,pEst8=-1,pEv16=0,pEv8=0;
    if(slice==SLP){
        if((flags&F_PSUB16)&&(!early||in[IN_P_C8]<in[IN_P_ME16])){
            pType=P_8x8;pPart=D_8x8p;pCost=in[IN_P_C8];
            if(flags&F_PSUB8) for(int i=0;i<4;i++){
                if(!early||in[IN_P_C4x4+i]<in[IN_P_ME8C+i]+in[IN_P_CMV4MID+i]){
                    int best=in[IN_P_C4x4+i],sub=D_L0_4x4;
                    if(in[IN_P_C8x4+i]<best){best=in[IN_P_C8x4+i];sub=D_L0_8x4;}
                    if(in[IN_P_C4x8+i]<best){best=in[IN_P_C4x8+i];sub=D_L0_4x8;}
                    pSub[i]=sub; pCost+=best-in[IN_P_ME8C+i];
                }
            }
            if(flags&F_PSUB8) pCost8A=pCost;
        }
        int thr=in[IN_P_ME8CMV+1]+in[IN_P_ME8CMV+2];
        if((flags&F_PSUB16)&&(!early||pCost8A<in[IN_P_ME16]+thr)){
            int avg=(in[IN_P_ME8CMV+2]+in[IN_P_ME8REF+2]+in[IN_P_ME8CMV+3]+in[IN_P_ME8REF+3]+1)>>1;
            pEst16=in[IN_P_SATD8+2]+in[IN_P_SATD8+3]+avg; pEv16=1;
            if(in[IN_P_C16x8]<pCost){pCost=in[IN_P_C16x8];pType=P_L0;pPart=D_16x8p;}
            int avg2=(in[IN_P_ME8CMV+1]+in[IN_P_ME8REF+1]+in[IN_P_ME8CMV+3]+in[IN_P_ME8REF+3]+1)>>1;
            pEst8=in[IN_P_SATD8+1]+in[IN_P_SATD8+3]+avg2; pEv8=1;
            if(in[IN_P_C8x16]<pCost){pCost=in[IN_P_C8x16];pType=P_L0;pPart=D_8x16p;}
        }
    }
    out[O_PT]=pType;out[O_PPART]=pPart;out[O_PCOST]=pCost;out[O_PC8A]=pCost8A;
    for(int i=0;i<4;i++)out[O_PSUB+i]=pSub[i];
    out[O_PEST16]=pEst16;out[O_PEST8]=pEst8;out[O_PEVAL16]=pEv16;out[O_PEVAL8]=pEv8;
    // B SATD selection
    int bType=B_L0_L0,bPart=D_16x16p,bCost=in[IN_B_L0];
    int bE16_0=-1,bE16_1=-1,bE8_0=-1,bE8_1=-1,bTry=0,bEv16=0,bEv8=0,bP16[2]={3,3},bP8[2]={3,3};
    if(slice==SLB){
        if(in[IN_B_L1]<bCost){bCost=in[IN_B_L1];bType=B_L1_L1;}
        if(in[IN_B_BI]<bCost){bCost=in[IN_B_BI];bType=B_BI_BI;}
        if(in[IN_B_DIR]<bCost){bCost=in[IN_B_DIR];bType=B_DIRECT;}
        if(flags&F_BSUB16){
            if(in[IN_B_C8BI]<bCost){bCost=in[IN_B_C8BI];bType=B_8x8;bPart=D_8x8p;}
            int e16[2],e8[2];
            for(int i=0;i<2;i++){
                int l0s=in[IN_B_SATD8+i*2]+in[IN_B_SATD8+i*2+1], l1s=in[IN_B_SATD8+4+i*2]+in[IN_B_SATD8+4+i*2+1], bis=in[IN_B_SATD8+8+i*2]+in[IN_B_SATD8+8+i*2+1];
                int a0=(in[IN_B_L0CMV+i*2]+in[IN_B_L0REF+i*2]+in[IN_B_L0CMV+i*2+1]+in[IN_B_L0REF+i*2+1]+1)>>1;
                int a1=(in[IN_B_L1CMV+i*2]+in[IN_B_L1REF+i*2]+in[IN_B_L1CMV+i*2+1]+in[IN_B_L1REF+i*2+1]+1)>>1;
                int best=COST_MAX,part=D_L0_8x8;
                if(l0s+a0<best){best=l0s+a0;part=D_L0_8x8;}
                if(l1s+a1<best){best=l1s+a1;part=D_L1_8x8;}
                if(bis+a0+a1<best){best=bis+a0+a1;part=D_BI_8x8;}
                e16[i]=best;bP16[i]=part;
                int l0s8=in[IN_B_SATD8+i]+in[IN_B_SATD8+i+2], l1s8=in[IN_B_SATD8+4+i]+in[IN_B_SATD8+4+i+2], bis8=in[IN_B_SATD8+8+i]+in[IN_B_SATD8+8+i+2];
                int a0b=(in[IN_B_L0CMV+i]+in[IN_B_L0REF+i]+in[IN_B_L0CMV+i+2]+in[IN_B_L0REF+i+2]+1)>>1;
                int a1b=(in[IN_B_L1CMV+i]+in[IN_B_L1REF+i]+in[IN_B_L1CMV+i+2]+in[IN_B_L1REF+i+2]+1)>>1;
                int best8=COST_MAX,part8=D_L0_8x8;
                if(l0s8+a0b<best8){best8=l0s8+a0b;part8=D_L0_8x8;}
                if(l1s8+a1b<best8){best8=l1s8+a1b;part8=D_L1_8x8;}
                if(bis8+a0b+a1b<best8){best8=bis8+a0b+a1b;part8=D_BI_8x8;}
                e8[i]=best8;bP8[i]=part8;
            }
            int mt16=B_L0_L0+(bP16[0]>>2)*3+(bP16[1]>>2); e16[1]+=lambda*B16COST[mt16];
            int t16=e16[0]+e16[1];
            int mt8=B_L0_L0+(bP8[0]>>2)*3+(bP8[1]>>2); e8[1]+=lambda*B16COST[mt8];
            int t8=e8[0]+e8[1];
            bE16_0=e16[0];bE16_1=e16[1];bE8_0=e8[0];bE8_1=e8[1];
            bTry=t16<t8;
            if(bTry&&(!early||t16<bCost)){bEv16=1; if(in[IN_B_C16x8BI]<bCost){bCost=in[IN_B_C16x8BI];bType=in[IN_B_T16x8];bPart=D_16x8p;}}
            if(!early||t8<bCost){bEv8=1; if(in[IN_B_C8x16BI]<bCost){bCost=in[IN_B_C8x16BI];bType=in[IN_B_T8x16];bPart=D_8x16p;}}
            if(!bTry&&(!early||t16<bCost)){bEv16=1; if(in[IN_B_C16x8BI]<bCost){bCost=in[IN_B_C16x8BI];bType=in[IN_B_T16x8];bPart=D_16x8p;}}
        }
    }
    out[O_BT]=bType;out[O_BPART]=bPart;out[O_BCOST]=bCost;
    out[O_BE16_0]=bE16_0;out[O_BE16_1]=bE16_1;out[O_BE8_0]=bE8_0;out[O_BE8_1]=bE8_1;
    out[O_BTRY]=bTry;out[O_BEVAL16]=bEv16;out[O_BEVAL8]=bEv8;
    out[O_BP16]=bP16[0];out[O_BP16+1]=bP16[1];out[O_BP8]=bP8[0];out[O_BP8+1]=bP8[1];
    // chroma
    int satdCh=COST_MAX,predCh=0,dirCh[7]; for(int i=0;i<7;i++)dirCh[i]=-1;
    { int row=availIdx(neigh); bool x3=TCH[row][3]>=0&&!lossless;
      for(int p=0;p<5;p++){int m=TCH[row][p]; if(m<0)break;
        int s=in[IN_U+m]+in[IN_V+m]+lambda*ueSize(x3?m:FIXCH[m]);
        dirCh[m]=s; if(s<satdCh){satdCh=s;predCh=m;} } }
    out[O_SCH]=satdCh;out[O_PCH]=predCh; for(int i=0;i<7;i++)out[O_DCH+i]=dirCh[i];
    int interSatd = slice==SLP?pCost:(slice==SLB?bCost:COST_MAX);
    int effInter = (slice!=SLI&&chrome)? interSatd-satdCh : interSatd;
    // I16
    int satd16=COST_MAX,pred16=-1,dir16[4]; for(int i=0;i<4;i++)dir16[i]=-1;
    int early16=0;
    if(!(flags&F_AVC)){
        static const int lut[11]={2,2,2,3,3,4,4,4,4,4,4};
        int spc=IMIN(subpel<0?0:subpel,10);
        int thr16=fast?(lut[spc]*effInter)>>1:COST_MAX;
        int row=availIdx(neigh);
        if(!lossless&&T16[row][3]>=0){
            for(int m=0;m<3;m++){dir16[m]=in[IN_S16+m]+lambda*ueSize(m); if(dir16[m]<satd16){satd16=dir16[m];pred16=m;}}
            if(satd16<=thr16){dir16[3]=in[IN_S16+3]+lambda*ueSize(3); if(dir16[3]<satd16){satd16=dir16[3];pred16=3;}}
        } else for(int p=0;p<5;p++){int m=T16[row][p]; if(m<0)break;
            int s=in[IN_S16+m]+lambda*ueSize(FIX16[m]);
            if(s<satd16){satd16=s;pred16=m;} dir16[m]=s; }
        if(slice==SLB) satd16+=lambda*BCOST[I_16x16];
        if(satd16>thr16) early16=1;
    }
    out[O_EARLY16]=early16; out[O_S16]=satd16; out[O_P16]=pred16;
    for(int i=0;i<4;i++)out[O_D16+i]=dir16[i];
    // I8
    int satd8=COST_MAX,i8CostVar=COST_MAX,i8Done=0,early8=0,pred8[4]={-1,-1,-1,-1};
    int dir8[4][16]; for(int a=0;a<4;a++)for(int b=0;b<16;b++)dir8[a][b]=-1;
    if(!early16&&(flags&F_I8F)){
        static const int div8[3]={1024,512,341}, thr8lut[11]={4,4,4,5,5,5,6,6,6,6,6};
        int iCost=lambda*4; if(slice==SLB)iCost+=lambda*BCOST[I_8x8];
        int thr8=mbrd?COST_MAX:IMIN(effInter,satd16);
        int idx=0;
        for(;;idx++){
            int tbl=(avoid&&((idx&1)!=0))?1:0, row=availIdx(in[IN_NEIGH8+idx]), ipred=in[IN_PRED8+idx];
            int best=COST_MAX,pmode=-1;
            if(!lossless&&T8[tbl][row][5]>=0){
                int adj[3]; for(int m=0;m<3;m++)adj[m]=in[IN_S8+idx*12+m];
                if(ipred<3)adj[ipred]-=3*lambda;
                for(int m=2;m>=0;m--){dir8[idx][m]=adj[m]+4*lambda; if(adj[m]<best){best=adj[m];pmode=m;}}
                for(int p=0;p<10;p++){int m=T8[tbl][row][p]; if(m<0)break; if(m<3)continue;
                    if(!(best>=0||mbrd>=2))break;
                    int s=in[IN_S8+idx*12+m]; if(ipred==fix4(m))s-=3*lambda;
                    if(s<best){best=s;pmode=m;} dir8[idx][m]=s+4*lambda; }
            } else for(int p=0;p<10;p++){int m=T8[tbl][row][p]; if(m<0)break;
                int s=in[IN_S8+idx*12+m]; if(ipred==fix4(m))s-=3*lambda;
                if(s<best){best=s;pmode=m;} dir8[idx][m]=s+4*lambda; }
            pred8[idx]=pmode; iCost+=best+3*lambda;
            if(idx==3||iCost>thr8)break;
        }
        i8CostVar=iCost;
        if(idx==3){satd8=iCost;i8Done=1;} else {satd8=COST_MAX;i8CostVar=(iCost*div8[idx])>>8;}
        int spc=IMIN(subpel<0?0:subpel,10);
        if(early&&IMIN(i8CostVar,satd16)>(effInter*thr8lut[spc])>>2)early8=1;
    }
    out[O_S8]=satd8;out[O_I8COST]=i8CostVar;out[O_I8DONE]=i8Done;out[O_EARLY8]=early8;
    for(int i=0;i<4;i++){out[O_P8+i]=pred8[i]; for(int m=0;m<16;m++)out[O_D8+i*16+m]=dir8[i][m];}
    // I4
    int satd4=COST_MAX,i4Done=0,pred4[16]; for(int i=0;i<16;i++)pred4[i]=-1;
    int dir4[16][12]; for(int a=0;a<16;a++)for(int b=0;b<12;b++)dir4[a][b]=-1;
    if(!early16&&!early8&&(flags&F_I4F)){
        int iCost=lambda*(24+16);
        int thr4=early?IMIN(IMIN(effInter,satd16),satd8):COST_MAX;
        if(early&&mbrd)thr4=thr4*(10-(fast?1:0))/8;
        if(slice==SLB)iCost+=lambda*BCOST[I_4x4];
        int idx=0;
        for(;;idx++){
            int tbl=(avoid&&((idx&5)==5))?1:0,row=availIdx(in[IN_NEIGH4+idx]),ipred=in[IN_PRED4+idx];
            int best=COST_MAX,pmode=-1;
            if(!lossless&&T4[tbl][row][5]>=0){
                int adj[3]; for(int m=0;m<3;m++)adj[m]=in[IN_S4+idx*12+m];
                if(ipred<3)adj[ipred]-=3*lambda;
                best=adj[2];pmode=2;
                if(adj[1]<best){best=adj[1];pmode=1;}
                if(adj[0]<best){best=adj[0];pmode=0;}
                for(int m=0;m<3;m++)dir4[idx][m]=adj[m];
                if(best>0)for(int p=0;p<10;p++){int m=T4[tbl][row][p]; if(m<0)break; if(m<3)continue;
                    int s=in[IN_S4+idx*12+m];
                    if(ipred==fix4(m)){s-=lambda*3; if(s<=0){best=s;pmode=m;dir4[idx][m]=s;break;}}
                    if(s<best){best=s;pmode=m;} dir4[idx][m]=s; }
            } else for(int p=0;p<10;p++){int m=T4[tbl][row][p]; if(m<0)break;
                int s=in[IN_S4+idx*12+m];
                if(ipred==fix4(m)){s-=lambda*3; if(s<=0){best=s;pmode=m;dir4[idx][m]=s;break;}}
                if(s<best){best=s;pmode=m;} dir4[idx][m]=s; }
            pred4[idx]=pmode; iCost+=best+3*lambda;
            if(iCost>thr4||idx==15)break;
        }
        if(idx==15){satd4=iCost;i4Done=1;}
    }
    out[O_S4]=satd4;out[O_I4DONE]=i4Done;
    for(int i=0;i<16;i++){out[O_P4+i]=pred4[i]; for(int m=0;m<12;m++)out[O_D4+i*12+m]=dir4[i][m];}
    int s16f=satd16,s8f=satd8,s4f=satd4;
    if(slice!=SLI&&chrome){s16f+=satdCh;s8f+=satdCh;s4f+=satdCh;}
    int preT,preP,preC;
    out[O_BSKIP]=(flags&F_DIRAV)&&in[IN_BSKIP_SSD]<=((6*lambda2+128)>>8);
    if(slice==SLP){
        int sParam=IMIN(interSatd,IMIN(IMIN(s16f,s8f),s4f));
        int thr=early?sParam*5/4+1:COST_MAX; out[O_PRDTHR]=thr;
        int rd16=in[IN_PRD16EX];
        if(rd16==COST_MAX&&(!early||in[IN_P_ME16]<=sParam*3/2))rd16=in[IN_PRD16];
        int rd16x8=in[IN_P_C16x8]<thr?in[IN_PRD16x8]:COST_MAX;
        int rd8x16=in[IN_P_C8x16]<thr?in[IN_PRD8x16]:COST_MAX;
        int rd8x8=pCost8A<thr?in[IN_PRD8x8]:COST_MAX;
        out[O_PRD16]=rd16;out[O_PRD16x8]=rd16x8;out[O_PRD8x16]=rd8x16;out[O_PRD8x8]=rd8x8;
        int srt[4],sbc[4],sch[4]; for(int i=0;i<4;i++){srt[i]=pSub[i];sbc[i]=-1;sch[i]=0;}
        if(pCost8A<thr&&(flags&F_PSUB8))for(int i=0;i<4;i++){
            int costs[4]={in[IN_P_C4x4+i],in[IN_P_C8x4+i],in[IN_P_C4x8+i],in[IN_P_ME8C+i]};
            int st=early?IMIN(IMIN(costs[0],costs[1]),IMIN(costs[2],costs[3]))*5/4:COST_MAX;
            int bt=D_L0_8x8,bc=-1; bool have=false;
            for(int stt=0;stt<=3;stt++){ if(costs[stt]>st)continue; if(stt==bt)continue;
                int cst=in[IN_SUBRD+i*4+stt]; if(!have||cst<bc){bc=cst;bt=stt;have=true;} }
            srt[i]=bt;sbc[i]=bc;sch[i]=(pSub[i]!=bt);
        }
        for(int i=0;i<4;i++){out[O_PSUBRD+i]=srt[i];out[O_PSUBBC+i]=sbc[i];out[O_PSUBCH+i]=sch[i];}
        if(mbrd){preT=P_L0;preP=D_16x16p;preC=rd16;
            if(rd16x8<preC){preC=rd16x8;preP=D_16x8p;}
            if(rd8x16<preC){preC=rd8x16;preP=D_8x16p;}
            if(rd8x8<preC){preC=rd8x8;preP=D_8x8p;preT=P_8x8;}
        } else {preT=pType;preP=pPart;preC=pCost;}
    } else if(slice==SLB){
        int thr=early?interSatd*(17+(psyRd?1:0))/16+1:COST_MAX; out[O_BRDTHR]=thr;
        int oD=in[IN_BRD_EX+0],o0=in[IN_BRD_EX+1],o1=in[IN_BRD_EX+2],oBI=in[IN_BRD_EX+3],o8=in[IN_BRD_EX+4],o16=in[IN_BRD_EX+5],o8x=in[IN_BRD_EX+6];
        if((flags&F_DIRAV)&&oD==COST_MAX)oD=in[IN_BRD_DIR];
        if(in[IN_B_L0]<thr&&o0==COST_MAX)o0=in[IN_BRD_L0];
        if(in[IN_B_L1]<thr&&o1==COST_MAX)o1=in[IN_BRD_L1];
        if(in[IN_B_BI]<thr&&oBI==COST_MAX)oBI=in[IN_BRD_BI];
        if(in[IN_B_C8BI]<thr&&o8==COST_MAX)o8=in[IN_BRD_8BI];
        if(in[IN_B_C16x8BI]<thr&&o16==COST_MAX)o16=in[IN_BRD_16BI];
        if(in[IN_B_C8x16BI]<thr&&o8x==COST_MAX)o8x=in[IN_BRD_8x16BI];
        out[O_BRD]=oD;out[O_BRD+1]=o0;out[O_BRD+2]=o1;out[O_BRD+3]=oBI;out[O_BRD+4]=o8;out[O_BRD+5]=o16;out[O_BRD+6]=o8x;
        if(mbrd){preT=B_SKIP;preP=D_16x16p;preC=in[IN_BSKIP_SSD];
            if(o0<preC){preC=o0;preT=B_L0_L0;}
            if(o1<preC){preC=o1;preT=B_L1_L1;}
            if(oBI<preC){preC=oBI;preT=B_BI_BI;}
            if(oD<preC){preC=oD;preT=B_DIRECT;}
            if(o16<preC){preC=o16;preT=in[IN_B_T16x8];preP=D_16x8p;}
            if(o8x<preC){preC=o8x;preT=in[IN_B_T8x16];preP=D_8x16p;}
            if(o8<preC){preC=o8;preT=B_8x8;preP=D_8x8p;}
        } else {preT=bType;preP=bPart;preC=bCost;}
    } else {
        preT=I_16x16;preP=D_16x16p;preC=satd16;
        if(satd4<preC){preC=satd4;preT=I_4x4;}
        if(satd8<preC){preC=satd8;preT=I_8x8;}
    }
    out[O_PRET]=preT;out[O_PREP]=preP;out[O_PREC]=preC;
    int finC=preC,finT=preT,finP=preP,trAp=0,trS=interSatd;
    if(slice!=SLI&&(flags&F_TRD)&&finC<COST_MAX){
        int rd8=in[IN_TRD8];
        if(finC>=rd8){trAp=1; if(finC>0)trS=(int)((int64_t)interSatd*rd8/finC); finC=rd8;}
    }
    out[O_TRAP]=trAp;out[O_TRS]=trS;out[O_TRC]=finC;
    if(slice==SLI){
        if(satdPcm<finC)finT=I_PCM;
    } else {
        if(s16f<finC){finC=s16f;finT=I_16x16;}
        if(s8f<finC){finC=s8f;finT=I_8x8;}
        if(s4f<finC){finC=s4f;finT=I_4x4;}
        if(satdPcm<finC){finC=satdPcm;finT=I_PCM;}
    }
    out[O_FINT]=finT;out[O_FINP]=finP;out[O_FINC]=finC;
}

// Independent transcription of the I-slice intra_rd decision layer.  RD
// candidates are supplied exactly as they would be returned by rd_cost_mb;
// no pixel encoder is hidden in this reference.
static void refIntraRd(const int32_t* in, int32_t* out){
    for(int i=0;i<IR_OUT_STRIDE;i++) out[i]=0;
    int qp=in[IR_QP], subpel=in[IR_SUBPEL], flags=in[IR_FLAGS];
    int threshold=in[IR_THRESH];
    if(!in[IR_EARLY]) threshold=COST_MAX;
    int mbrd=(subpel>=6)+(subpel>=8)+(subpel>=10);
    int rd16=COST_MAX,rd4=COST_MAX,rd8=COST_MAX;
    if(in[IR_SATD16]<threshold) rd16=in[IR_RD16];
    if(in[IR_SATD4]<threshold) rd4=in[IR_RD4];
    if(in[IR_SATD8]<threshold) rd8=in[IR_RD8];
    uint64_t pcm64=((uint64_t)3088*(uint64_t)LAMBDA2_TAB[qp]+128)>>8;
    int pcm=(! (flags&F_AVC) && !(flags&F_PSYRD) && mbrd && pcm64<COST_MAX)
        ? (int)pcm64 : COST_MAX;
    int type=I_16x16,cost=rd16;
    if(rd4<cost){cost=rd4;type=I_4x4;}
    if(rd8<cost){cost=rd8;type=I_8x8;}
    if(pcm<cost) type=I_PCM;
    out[IR_O_RD16]=rd16; out[IR_O_RD4]=rd4; out[IR_O_RD8]=rd8;
    out[IR_O_TYPE]=type; out[IR_O_COST]=cost; out[IR_O_PCM]=pcm;
    out[IR_O_THRESH]=threshold; out[IR_O_MBRD]=mbrd;
}

// ---- fixture generation ----

static void fillPattern(int32_t* in, int pattern, std::mt19937& rng){
    auto rnd=[&](int hi){ return (int)(rng()%(unsigned)hi); };
    for(int i=IN_S16;i<IN_STRIDE;i++) in[i]=0;
    int base = pattern==0?0:(pattern==1?5000:(pattern==2?200000:1000));
    for(int m=0;m<4;m++){ in[IN_S16+m]= pattern==3? rnd(100000) : base + (pattern==4?1000:m*3000); in[IN_U+m]=pattern==3?rnd(50000):base/4+m*777; in[IN_V+m]=pattern==3?rnd(50000):base/4+(3-m)*555; }
    for(int m=4;m<7;m++){ in[IN_U+m]=pattern==3?rnd(50000):base/4+m*111; in[IN_V+m]=pattern==3?rnd(50000):base/4+m*222; }
    for(int b=0;b<4;b++) for(int m=0;m<12;m++)
        in[IN_S8+b*12+m]= pattern==3?rnd(80000):(pattern==4?4321:base/2 + ((m+b*3)%9)*1234 + (m== (b%9)?0:9999));
    for(int b=0;b<16;b++) for(int m=0;m<12;m++)
        in[IN_S4+b*12+m]= pattern==3?rnd(40000):(pattern==4?2222:base/4 + ((m*7+b)%9)*777 + (b%5)*13);
    // inter candidates: structured so each partition/type can win
    int v=rng();
    in[IN_P_ME16]=30000+ (v%4)*20000; in[IN_P_C8]=30000+((v>>2)%4)*20000;
    for(int i=0;i<4;i++){ in[IN_P_ME8C+i]=in[IN_P_C8]/4 + i*1000; in[IN_P_ME8CMV+i]=100+i*37; in[IN_P_ME8REF+i]=50+i*11;
        in[IN_P_C4x4+i]=in[IN_P_ME8C+i]+ (i==0?-500:2000); in[IN_P_C8x4+i]=in[IN_P_ME8C+i]+300; in[IN_P_C4x8+i]=in[IN_P_ME8C+i]+900;
        in[IN_P_CMV4MID+i]=80+i*20; in[IN_P_SATD8+i]=in[IN_P_ME8C+i]-150; }
    in[IN_P_C16x8]=25000+((v>>4)%4)*20000; in[IN_P_C8x16]=25000+((v>>6)%4)*20000;
    in[IN_B_L0]=30000; in[IN_B_L1]=30000+((v>>3)%3)*15000; in[IN_B_BI]=30000+((v>>5)%3)*15000; in[IN_B_DIR]=30000+((v>>7)%3)*15000;
    in[IN_B_C8BI]=28000;
    for(int i=0;i<12;i++) in[IN_B_SATD8+i]=7000+i*400;
    for(int i=0;i<4;i++){ in[IN_B_L0CMV+i]=100+i*31; in[IN_B_L0REF+i]=40+i*7; in[IN_B_L1CMV+i]=120+i*29; in[IN_B_L1REF+i]=60+i*5; }
    in[IN_B_C16x8BI]=26000; in[IN_B_C8x16BI]=26000; in[IN_B_T16x8]=10; in[IN_B_T8x16]=13;
    in[IN_PRD16EX]=COST_MAX; in[IN_PRD16]=29000; in[IN_PRD16x8]=27000; in[IN_PRD8x16]=27000; in[IN_PRD8x8]=35000;
    for(int i=0;i<16;i++) in[IN_SUBRD+i]=20000+i*700;
    in[IN_BRD_DIR]=29000; in[IN_BRD_L0]=28000; in[IN_BRD_L1]=28000; in[IN_BRD_BI]=28000; in[IN_BRD_8BI]=31000; in[IN_BRD_16BI]=30000; in[IN_BRD_8x16BI]=30000;
    for(int i=0;i<7;i++) in[IN_BRD_EX+i]=COST_MAX;
    in[IN_TRD8]=26000; in[IN_BSKIP_SSD]=20000;
    if(pattern==3){ // randomise inter too
        for(int i=IN_P_ME16;i<IN_STRIDE;i++) in[i]=rnd(120000);
        for(int i=0;i<12;i++) in[IN_B_SATD8+i]=rnd(60000);
        in[IN_B_T16x8]=8+rnd(9); in[IN_B_T8x16]=8+rnd(9);
        in[IN_PRD16EX]= (rng()%4==0)? rnd(120000):COST_MAX;
        for(int i=0;i<7;i++) in[IN_BRD_EX+i]= (rng()%4==0)? rnd(120000):COST_MAX;
        in[IN_BSKIP_SSD]=rnd(150000); in[IN_TRD8]=rnd(120000);
    }
}
static int effChromaQpFixed(int qp){
    // 8-bit i_chroma_qp_table[SPEC_QP(qp)+12]: index12=QP(0)=0 .. index17=QP(5)=5,
    // then QP(6..) shifted: table value for spec s is: s<=28? s : (from macroblock.h rows)
    static const int specTab[52]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,29,30,31,32,32,33,34,34,35,35,36,36,37,37,37,38,38,38,39,39,39,39};
    int spec=qp>51?51:qp;
    return specTab[spec]+(qp>51?qp-51:0);
}

int main(int argc,char**argv){
    if(argc<2){ std::fprintf(stderr,"usage: %s shader.spv\n",argv[0]); return 2; }
    byteexact::Gpu gpu;
    long mismatches=0, compared=0;
    auto cmpWords=[&](const char* tag,int caseIdx,const uint32_t* got,const int32_t* exp,int n){
        for(int i=0;i<n;i++){ compared++; if(got[i]!=(uint32_t)exp[i]){ if(mismatches<20) std::fprintf(stderr,"MISMATCH %s case %d word %d exp %d got %u\n",tag,caseIdx,i,exp[i],got[i]); mismatches++; } }
    };
    // ---- task 0: cost tables ----
    {
        struct Cfg{int qp,mv,inter;};
        std::vector<Cfg> cfgs; std::vector<int32_t> in, expv;
        for(int qp=0;qp<82;qp++) for(int mv:{1,4,16,32}) for(int il:{0,1}) cfgs.push_back({qp,mv,il});
        std::vector<std::vector<uint32_t>> bufs(2);
        bufs[0].assign(cfgs.size()*3,0); bufs[1].assign(cfgs.size()*629,0xdeadbeefu);
        for(size_t c=0;c<cfgs.size();c++){ bufs[0][c*3]=cfgs[c].qp; bufs[0][c*3+1]=cfgs[c].mv; bufs[0][c*3+2]=cfgs[c].inter; }
        std::vector<uint32_t> push={0,(uint32_t)cfgs.size(),3,629};
        gpu.run(argv[1],bufs,push,(uint32_t)cfgs.size());
        for(size_t c=0;c<cfgs.size();c++){
            int n=2*4*(cfgs[c].mv<<cfgs[c].inter);
            int lambda=LAMBDA_TAB[cfgs[c].qp];
            std::vector<int32_t> e(629,(int32_t)0xdeadbeefu); // unused cost_mv slots must stay untouched
            for(int i=0;i<=n;i++){ float logs=i? (float)(log2f((float)(i+1))*2.0f+1.718f):0.718f;
                int v=(int)(lambda*logs+0.5f); e[i]=IMIN(v,65535); }
            for(int i=0;i<3;i++)for(int j=0;j<33;j++) e[513+i*33+j]= i?IMIN(lambda*bsTe(i,j),65535):0;
            for(int i=0;i<17;i++) e[612+i]=(3*lambda*(i!=8))&65535;
            cmpWords("cost",(int)c,&bufs[1][c*629],e.data(),629);
        }
        std::printf("cost cases=%zu\n",cfgs.size());
    }
    // ---- task 1: decision cases ----
    {
        std::mt19937 rng(12345);
        std::vector<std::vector<int32_t>> cases;
        const int neighOpts[6]={0,MB_LEFT,MB_TOP,MB_LEFT|MB_TOP,MB_LEFT|MB_TOP|MB_TOPLEFT,MB_TOP|MB_TOPLEFT};
        for(int slice:{SLI,SLP,SLB}) for(int qp:{0,18,26,38,51}) for(int subpel:{0,3,6,8,10}) for(int pat=0;pat<5;pat++){
            std::vector<int32_t> in(IN_STRIDE,0);
            in[IN_QP]=qp; in[IN_SLICE]=slice; in[IN_SUBPEL]=subpel; in[IN_EFFCQP]=effChromaQpFixed(qp);
            in[IN_NEIGH]=neighOpts[(slice+qp+subpel+pat)%6];
            int flags=F_I8F|F_I4F|F_PSUB16|F_PSUB8|F_BSUB16;
            if(pat%2)flags|=F_FAST;
            if(pat==2)flags|=F_CHROME;
            if(pat==3)flags|=F_AVOID|F_DIRAV;
            if(pat==4)flags|=F_PSYRD|F_BPSY|F_TRD;
            if(subpel>=8)flags|=F_TRD;
            if((slice+pat)%3==0)flags|=F_LOSSLESS;
            if(pat==1&&(subpel%2))flags|=F_AVOID;
            in[IN_FLAGS]=flags;
            for(int i=0;i<4;i++)in[IN_NEIGH8+i]=neighOpts[(pat+i)%6];
            for(int i=0;i<16;i++)in[IN_NEIGH4+i]=neighOpts[(pat*i+subpel)%6];
            for(int i=0;i<4;i++)in[IN_PRED8+i]=(pat+i)%12;
            for(int i=0;i<16;i++)in[IN_PRED4+i]=(pat*3+i)%12;
            fillPattern(in.data(),pat,rng);
            in[IN_QP]=qp; in[IN_SLICE]=slice; in[IN_SUBPEL]=subpel; in[IN_EFFCQP]=effChromaQpFixed(qp); in[IN_FLAGS]=flags; in[IN_NEIGH]=neighOpts[(slice+qp+subpel+pat)%6];
            cases.push_back(in);
        }
        // random fuzz
        for(int f=0;f<400;f++){
            std::vector<int32_t> in(IN_STRIDE,0);
            in[IN_QP]=rng()%82; in[IN_SLICE]=rng()%3; in[IN_SUBPEL]=rng()%11;
            in[IN_EFFCQP]=effChromaQpFixed(in[IN_QP]);
            in[IN_NEIGH]=neighOpts[rng()%6];
            int flags=0;
            if(rng()%2)flags|=F_I8F; if(rng()%2)flags|=F_I4F; if(rng()%2)flags|=F_PSUB16; if(rng()%2)flags|=F_PSUB8;
            if(rng()%2)flags|=F_BSUB16; if(rng()%2)flags|=F_FAST; if(rng()%2)flags|=F_AVOID; if(rng()%3==0)flags|=F_LOSSLESS;
            if(rng()%4==0)flags|=F_AVC; if(rng()%3==0)flags|=F_PSYRD; if(rng()%2)flags|=F_CHROME; if(rng()%2)flags|=F_DIRAV;
            if(rng()%2)flags|=F_BPSY; if(rng()%2)flags|=F_TRD;
            in[IN_FLAGS]=flags;
            for(int i=0;i<4;i++)in[IN_NEIGH8+i]=neighOpts[rng()%6];
            for(int i=0;i<16;i++)in[IN_NEIGH4+i]=neighOpts[rng()%6];
            for(int i=0;i<4;i++)in[IN_PRED8+i]=rng()%12;
            for(int i=0;i<16;i++)in[IN_PRED4+i]=rng()%12;
            fillPattern(in.data(),3,rng); // overwrites only words >= IN_S16; scalars at 0..45 preserved
            cases.push_back(in);
        }
        // NOTE fuzz loop: fillPattern(3) overwrites words >=IN_P_ME16 only, scalars preserved except flags/QP restored by construction order above.
        std::vector<std::vector<uint32_t>> bufs(2);
        bufs[0].assign(cases.size()*IN_STRIDE,0); bufs[1].assign(cases.size()*OUT_STRIDE,0xdeadbeefu);
        for(size_t c=0;c<cases.size();c++) for(int i=0;i<IN_STRIDE;i++) bufs[0][c*IN_STRIDE+i]=(uint32_t)cases[c][i];
        std::vector<uint32_t> push={1,(uint32_t)cases.size(),IN_STRIDE,OUT_STRIDE};
        gpu.run(argv[1],bufs,push,(uint32_t)cases.size());
        for(size_t c=0;c<cases.size();c++){
            std::vector<int32_t> e(OUT_STRIDE);
            refDecision(cases[c].data(),e.data());
            cmpWords("decision",(int)c,&bufs[1][c*OUT_STRIDE],e.data(),OUT_STRIDE);
        }
        std::printf("decision cases=%zu\n",cases.size());
    }
    // ---- task 2: I-slice intra_rd decision layer ----
    {
        std::mt19937 rng(9876);
        std::vector<std::vector<int32_t>> cases;
        auto addCase=[&](int qp,int subpel,int flags,int s16,int s4,int s8,
                         int r16,int r4,int r8,int threshold,int early){
            std::vector<int32_t> in(IR_IN_STRIDE,0);
            in[IR_QP]=qp; in[IR_SUBPEL]=subpel; in[IR_FLAGS]=flags;
            in[IR_SATD16]=s16; in[IR_SATD4]=s4; in[IR_SATD8]=s8;
            in[IR_RD16]=r16; in[IR_RD4]=r4; in[IR_RD8]=r8;
            in[IR_THRESH]=threshold; in[IR_EARLY]=early;
            cases.push_back(in);
        };
        for(int qp:{0,22,26,51}) for(int subpel:{0,6,7,8,10,11}) for(int pat=0;pat<9;pat++){
            int s16=100,s4=100,s8=100,r16=500,r4=400,r8=300;
            int threshold=COST_MAX,early=pat&1,flags=0;
            if(pat==1){r16=500;r4=400;r8=600;}                 // I4 wins
            if(pat==2){r16=300;r4=400;r8=500;}                 // I16 wins
            if(pat==3){r16=400;r4=400;r8=400;}                 // strict ties keep I16
            if(pat==4){s16=COST_MAX;r16=1;}                    // gated I16 candidate
            if(pat==5){s16=400;s4=300;s8=200;r16=1;r4=500;r8=600;threshold=350;early=1;}
            if(pat==6)flags=F_AVC;                             // PCM disabled
            if(pat==7)flags=F_PSYRD;                           // PCM disabled
            if(pat==8){r16=40000;r4=50000;r8=60000;}           // PCM can win at QP22/subme7
            addCase(qp,subpel,flags,s16,s4,s8,r16,r4,r8,threshold,early);
        }
        for(int f=0;f<400;f++){
            const int values[]={0,1,100,400,COST_MAX-1,COST_MAX};
            int qp=int(rng()%82),subpel=int(rng()%12);
            int flags=(rng()%5==0?F_AVC:0)|(rng()%5==0?F_PSYRD:0);
            addCase(qp,subpel,flags,values[rng()%6],values[rng()%6],values[rng()%6],
                    values[rng()%6],values[rng()%6],values[rng()%6],values[rng()%6],int(rng()%2));
        }
        std::vector<std::vector<uint32_t>> bufs(2);
        bufs[0].assign(cases.size()*IR_IN_STRIDE,0);
        bufs[1].assign(cases.size()*IR_OUT_STRIDE,0xdeadbeefu);
        for(size_t c=0;c<cases.size();c++) for(int i=0;i<IR_IN_STRIDE;i++)
            bufs[0][c*IR_IN_STRIDE+i]=(uint32_t)cases[c][i];
        std::vector<uint32_t> push={2,(uint32_t)cases.size(),IR_IN_STRIDE,IR_OUT_STRIDE};
        gpu.run(argv[1],bufs,push,(uint32_t)cases.size());
        for(size_t c=0;c<cases.size();c++){
            std::vector<int32_t> expected(IR_OUT_STRIDE);
            refIntraRd(cases[c].data(),expected.data());
            cmpWords("intra_rd",(int)c,&bufs[1][c*IR_OUT_STRIDE],expected.data(),IR_OUT_STRIDE);
        }
        std::printf("intra_rd cases=%zu\n",cases.size());
    }
    std::printf("compared words=%ld mismatches=%ld\n",compared,mismatches);
    if(mismatches){ std::printf("FAIL\n"); return 1; }
    std::printf("PASS\n"); return 0;
}

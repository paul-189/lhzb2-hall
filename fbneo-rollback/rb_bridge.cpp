// rb_bridge.cpp — FBNeo 回滚联网桥（R1）
// 由 build-fbneo-rollback.sh 追加到 src/burner/sdl/main.cpp（与 web_bridge.cpp 并列）。
// 把 FBNeo 从「黑盒自走循环」改造成「可手动逐帧＋快照＋逐帧输入」的回滚核心。
// 回滚三要件（burn.h 已核实）：
//   1) 手动逐帧：run.cpp 循环补丁加 step 模式，rb_step(n) 请求 n 帧，无 pacing 快跑（重算用）。
//   2) 快照：复用 BurnStateSave/BurnStateLoad 到 MEMFS /save/rb.fs（RAM backed），
//      JS 侧 FS.readFile/writeFile 取字节做环形快照缓冲。
//   3) 逐帧输入：BurnDrvGetInputInfo 拿 pVal，rb_set_input(i,v) 直写驱动输入锁存。
//   人数：BurnDrvGetMaxPlayers() 运行时返回原生最大人数（不设上限）。
// 注意：输入直写 pVal 须绕过 SDL burner 键盘/手柄处理（inp_sdl2.cpp 覆盖 GameInp）；
//       step 模式下 burner 输入处理应跳过，由 JS 每帧注入。建时迭代核实。
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <cstdio>
#include <cstring>
#include <cstdint>
extern int bWebPaused;     // web_bridge.cpp
extern int bWebQuit;       // web_bridge.cpp
// step 模式状态（run.cpp 循环补丁读这些）
int bRbStepMode = 0;       // 1=手动步进（回滚）；0=自走 pacing
int nRbStepFrames = 0;     // 待推进帧数；循环每跑一帧减 1
int nRbFrameCount = 0;     // 自 init 累计推进帧（双方同步基准）
extern "C" {
static INT16 g_rb_audio[32768];  // 帧声音缓冲（同 libretro g_audio_buf）
EMSCRIPTEN_KEEPALIVE int rb_max_players(void){ if(!bDrvOkay) return 0; return BurnDrvGetMaxPlayers(); }
EMSCRIPTEN_KEEPALIVE const char* rb_driver_name(void){ if(!bDrvOkay) return ""; return BurnDrvGetText(DRV_NAME); }
EMSCRIPTEN_KEEPALIVE int rb_frame_count(void){ return nRbFrameCount; }
EMSCRIPTEN_KEEPALIVE void rb_set_step_mode(int on){ bRbStepMode=on?1:0; if(!on) nRbStepFrames=0; }
EMSCRIPTEN_KEEPALIVE void rb_step(int n){ if(n<0)n=0; bRbStepMode=1; bWebPaused=0; nRbStepFrames=n; }
EMSCRIPTEN_KEEPALIVE int rb_pending(void){ return nRbStepFrames; }
EMSCRIPTEN_KEEPALIVE int rb_save(void){ if(!bDrvOkay) return 0; return BurnStateSave("/save/rb.fs",1)==0?1:0; }
EMSCRIPTEN_KEEPALIVE int rb_load(void){ if(!bDrvOkay) return 0; return BurnStateLoad("/save/rb.fs",1,NULL)==0?1:0; }
EMSCRIPTEN_KEEPALIVE int rb_input_count(void){ if(!bDrvOkay) return 0; int n=0; struct BurnInputInfo bii; while(BurnDrvGetInputInfo(&bii,n)==0) n++; return n; }
EMSCRIPTEN_KEEPALIVE const char* rb_input_name(int i){ static struct BurnInputInfo bii; if(BurnDrvGetInputInfo(&bii,i)!=0) return ""; return bii.szName?bii.szName:""; }
EMSCRIPTEN_KEEPALIVE int rb_set_input(int i,int v){ struct BurnInputInfo bii; if(BurnDrvGetInputInfo(&bii,i)!=0) return 0; if(!bii.pVal) return 0; *bii.pVal=(unsigned char)(v?1:0); return 1; }

// ---- DIP 枚举 + 拨码字节直读直写（2026-12-01，对齐线A 的 hall_dip/hall_dip_get）----
// BurnDIPInfo(burn.h 已核实) = { INT32 nInput; UINT8 nFlags; UINT8 nMask; UINT8 nSetting; char* szText; }
//   nFlags==0xfe ⇒ 组头，nMask 存该组选项数；其余行 ⇒ 选项：nInput 是【输入表下标】，
//   指向驱动里那条 BIT_DIPSWITCH 输入（pVal 就是驱动内 static DrvDips 的字节地址）。
// 应用一个选项 = 把该字节按 (~nMask | nSetting) 改写；回读 = 读同一字节 ⇒ 可自证生效。
EMSCRIPTEN_KEEPALIVE int rb_dip_count(void){ if(!bDrvOkay) return 0; int n=0; struct BurnDIPInfo pdi;
  while(n<8192 && BurnDrvGetDIPInfo(&pdi,n)==0) n++; return n; }
EMSCRIPTEN_KEEPALIVE int rb_dip_input(int i){ struct BurnDIPInfo pdi; if(BurnDrvGetDIPInfo(&pdi,i)!=0) return -1; return pdi.nInput; }
EMSCRIPTEN_KEEPALIVE int rb_dip_flags(int i){ struct BurnDIPInfo pdi; if(BurnDrvGetDIPInfo(&pdi,i)!=0) return -1; return pdi.nFlags; }
EMSCRIPTEN_KEEPALIVE int rb_dip_mask(int i){ struct BurnDIPInfo pdi; if(BurnDrvGetDIPInfo(&pdi,i)!=0) return -1; return pdi.nMask; }
EMSCRIPTEN_KEEPALIVE int rb_dip_setting(int i){ struct BurnDIPInfo pdi; if(BurnDrvGetDIPInfo(&pdi,i)!=0) return -1; return pdi.nSetting; }
EMSCRIPTEN_KEEPALIVE const char* rb_dip_text(int i){ static struct BurnDIPInfo pdi;
  if(BurnDrvGetDIPInfo(&pdi,i)!=0) return ""; return pdi.szText?pdi.szText:""; }
// 输入项 pVal 的堆地址：JS 用 HEAPU8 直接读写（拨码字节＝BIT_DIPSWITCH 项的 pVal）。0=无效。
EMSCRIPTEN_KEEPALIVE int rb_input_val_addr(int i){ struct BurnInputInfo bii;
  if(BurnDrvGetInputInfo(&bii,i)!=0) return 0; return (int)(unsigned long long)(uintptr_t)bii.pVal; }

// ---- 同步单帧（rollback-netcode Game.step 用，同步非ASYNCIFY）----
// 直调 BurnDrvFrame：它读驱动输入锁存（rb_set_input 已写），不调 InputMake（ burner 实时轮询），
// 复用 boot 设好的 pBurnDraw/pBurnSoundOut。一帧确定性单元（R2 已证 RunFrame 确定）。
EMSCRIPTEN_KEEPALIVE void rb_tick(void)
{
	if (!bDrvOkay) return;
	pBurnSoundOut = g_rb_audio;   // 声音写进静态缓冲（否则 NULL 静音）
	BurnDrvFrame();
}
// 帧缓冲直读（绕 VidPaint 的 GL，headless 下 GL 刷屏越界）。JS 读 HEAPU8 转 RGBA 画 2D canvas。
EMSCRIPTEN_KEEPALIVE INT32 rb_framebuf(void){ return (INT32)(uintptr_t)pVidImage; }
EMSCRIPTEN_KEEPALIVE INT32 rb_vidwidth(void){ return nVidWidth; }
EMSCRIPTEN_KEEPALIVE INT32 rb_vidheight(void){ return nVidHeight; }
EMSCRIPTEN_KEEPALIVE INT32 rb_viddepth(void){ return nVidDepth; }
// 渲染开关：回滚重算时 off（pBurnDraw=NULL 跳视频，快）；显示帧 on。
EMSCRIPTEN_KEEPALIVE void rb_setrender(int on){ pBurnDraw = on ? pVidImage : (UINT8*)0; }
// 声音缓冲直读（帧钟同步喂 Web Audio）。pBurnSoundOut 每帧 nAudNextSound 字节 16bit 立体声。
EMSCRIPTEN_KEEPALIVE INT32 rb_soundbuf(void){ void* p=(void*)g_rb_audio; return (INT32)(uintptr_t)p; }
EMSCRIPTEN_KEEPALIVE INT32 rb_soundlen(void){ return nBurnSoundLen; }  // 样本/帧（立体声16bit→字节×4）
EMSCRIPTEN_KEEPALIVE INT32 rb_soundrate(void){ return nBurnSoundRate; }
EMSCRIPTEN_KEEPALIVE INT32 rb_audnext(void){ void* p=(void*)nAudNextSound; return (INT32)(uintptr_t)p; }
EMSCRIPTEN_KEEPALIVE INT32 rb_drvwidth(void){ INT32 w=0,h=0; BurnDrvGetVisibleSize(&w,&h); return w; }
EMSCRIPTEN_KEEPALIVE INT32 rb_drvheight(void){ INT32 w=0,h=0; BurnDrvGetVisibleSize(&w,&h); return h; }


// ---- NVRAM 持久化（NeoGeo BIOS 的 SoftDIP/高分存在这里；写法照 src/burner/nvram.cpp）----
// 出处 src/burn/state.h（经 burner.h→burn.h→state.h 可见）：
//   struct BurnArea { void *Data; UINT32 nLen; INT32 nAddress; char *szName; };
//   extern INT32 (__cdecl *BurnAcb)(struct BurnArea* pba);
//   INT32 BurnAreaScan(INT32 nAction, INT32* pnMin);
//   ACB_READ=(1<<0) ACB_WRITE=(1<<1) ACB_NVRAM=(1<<3)
static UINT8* rbNvPtr = NULL;
static UINT8* rbNvBuf = NULL;
static INT32  rbNvLen = 0;
static INT32 __cdecl rbNvLenAcb(struct BurnArea* pba){ rbNvLen += (INT32)pba->nLen; return 0; }
static INT32 __cdecl rbNvReadAcb(struct BurnArea* pba){ if(rbNvPtr && pba->nLen){ memcpy(rbNvPtr, pba->Data, pba->nLen); rbNvPtr += pba->nLen; } return 0; }
static INT32 __cdecl rbNvWriteAcb(struct BurnArea* pba){ if(rbNvPtr && pba->nLen){ memcpy(pba->Data, rbNvPtr, pba->nLen); rbNvPtr += pba->nLen; } return 0; }

// 本驱动 NVRAM 总字节数（0＝该机台没有 NVRAM，例如大部分非 NeoGeo）
EMSCRIPTEN_KEEPALIVE INT32 rb_nv_len(void){ INT32 nMin = 0; rbNvLen = 0; BurnAcb = rbNvLenAcb;
  BurnAreaScan(ACB_NVRAM | ACB_READ, &nMin); return rbNvLen; }
// 把当前 NVRAM 收进内部缓冲，返回其堆地址（JS 用 HEAPU8.subarray 取字节）。0＝失败。
EMSCRIPTEN_KEEPALIVE INT32 rb_nv_save(void){ INT32 n = rb_nv_len(); if(n <= 0) return 0;
  if(rbNvBuf) free(rbNvBuf); rbNvBuf = (UINT8*)malloc(n); if(!rbNvBuf) return 0;
  rbNvPtr = rbNvBuf; BurnAcb = rbNvReadAcb; INT32 m = 0; BurnAreaScan(ACB_NVRAM | ACB_READ, &m);
  return (INT32)(uintptr_t)rbNvBuf; }
// JS 写 NVRAM 用的暂存缓冲（核心自己 malloc 并长期持有，按需扩容；JS 不需要 free）。
static UINT8* rbNvStage = NULL;
static INT32  rbNvStageLen = 0;
EMSCRIPTEN_KEEPALIVE INT32 rb_nv_stage(INT32 n){ if(n<=0) return 0;
  if(rbNvStageLen < n){ if(rbNvStage) free(rbNvStage); rbNvStage=(UINT8*)malloc((size_t)n);
    if(!rbNvStage){ rbNvStageLen=0; return 0; } rbNvStageLen=n; }
  memset(rbNvStage,0,(size_t)rbNvStageLen); return (INT32)(uintptr_t)rbNvStage; }

// 把 JS 预先写好的一整块字节灌回 NVRAM（开机后立刻调＝恢复上次 SoftDIP/高分）。1＝成功。
EMSCRIPTEN_KEEPALIVE INT32 rb_nv_load(INT32 ptr){ if(!ptr) return 0;
  rbNvPtr = (UINT8*)(uintptr_t)ptr; BurnAcb = rbNvWriteAcb; INT32 m = 0;
  BurnAreaScan(ACB_NVRAM | ACB_WRITE, &m); return 1; }

} // extern "C"
#endif

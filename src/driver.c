/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Copyright (C) 2026 Adam Polkosnik */
/*
 * macmini.audio - AHI driver (V6, OS4 "main" interface) for the Mac mini
 * G4's built-in audio (Toonie DAC on MacIO's I2S cell). Playback only.
 *
 * ahi.device's mixing routines with timing: on each completed DMA period
 * (MMA_PER_FRAMES frames) the output DMA interrupt queues a software
 * interrupt that refills that period by calling the player and mixer hooks
 * as often as needed (leftover mixed frames carry over to the next period).
 */
#include <exec/exec.h>
#include <exec/interrupts.h>
#include <exec/resident.h>
#include <dos/dos.h>
#include <utility/hooks.h>
#include <devices/ahi.h>
#include <libraries/ahi_sub.h>
#include <proto/exec.h>
#include <proto/utility.h>
#include <interfaces/ahi_sub.h>

#include "hw.h"

#define VERSION   6
#define REVISION  2
#define VSTRING   "macmini.audio 6.2 (7.12.2026)\r\n"

struct ExecIFace *IExec;
struct UtilityIFace *IUtility;
struct Library *UtilityBase;

struct MMABase {
    struct Library lib;
    BPTR seglist;
};

struct mma {
    struct AHIAudioCtrlDrv *ac;
    struct mma_ring ring;
    struct Interrupt hwint;
    struct Interrupt softint;
    int16 *mixbuf;
    uint32 mixbuf_size;
    uint32 mix_left;            /* mixed frames not yet copied */
    uint32 mix_pos;             /* first of them, in frames */
    volatile uint32 pending;    /* periods to refill (bit mask) */
    uint32 next_done;           /* period the DMA completes next */
    uint32 next_fill;           /* period to refill next */
    uint32 rate;
    int playing;
    int hw_installed;
    uint32 periods, underruns;
};

static int hw_ready;

void *memset(void *d, int c, unsigned long n)
{
    uint8 *p = d;
    while (n--)
        *p++ = c;
    return d;
}

void *memcpy(void *d, const void *s, unsigned long n)
{
    uint8 *p = d;
    const uint8 *q = s;
    while (n--)
        *p++ = *q++;
    return d;
}

/* ------------------------------------------------------------------ */

static void fill_period(struct mma *m, uint32 p)
{
    struct AHIAudioCtrlDrv *ac = m->ac;
    uint32 *dst = (uint32 *)m->ring.buf[p];
    uint32 left = MMA_PER_FRAMES, n, i;
    int stereo = ac->ahiac_BuffType == AHIST_S16S;

    while (left) {
        if (m->mix_left == 0) {
            if (ac->ahiac_PlayerFunc)
                IUtility->CallHookPkt(ac->ahiac_PlayerFunc, ac, NULL);
            if (!ac->ahiac_MixerFunc || !m->mixbuf || ac->ahiac_BuffSamples == 0 ||
                ac->ahiac_BuffSamples * (stereo ? 4 : 2) > m->mixbuf_size) {
                for (i = 0; i < left; i++)
                    *dst++ = 0;
                m->underruns++;
                break;
            }
            IUtility->CallHookPkt(ac->ahiac_MixerFunc, ac, m->mixbuf);
            m->mix_left = ac->ahiac_BuffSamples;
            m->mix_pos = 0;
        }
        n = left < m->mix_left ? left : m->mix_left;
        if (stereo) {
            const uint32 *src = (const uint32 *)m->mixbuf + m->mix_pos;
            for (i = 0; i < n; i++)
                *dst++ = *src++;
        } else {
            const uint16 *src = (const uint16 *)m->mixbuf + m->mix_pos;
            for (i = 0; i < n; i++, src++)
                *dst++ = ((uint32)*src << 16) | *src;
        }
        m->mix_pos += n;
        m->mix_left -= n;
        left -= n;
    }
    IExec->CacheClearE(m->ring.buf[p], MMA_PER_BYTES, CACRF_ClearD);
}

/* software interrupt: refill the periods the DMA has finished */
static uint32 soft_handler(struct ExceptionContext *ctx, struct ExecBase *sb, struct mma *m)
{
    if ((m->periods & 15) == 0)
        hw_outputs_update();            /* headphones plugged in or out */
    while (m->playing && (m->pending & (1u << m->next_fill))) {
        fill_period(m, m->next_fill);
        IExec->Disable();
        m->pending &= ~(1u << m->next_fill);
        IExec->Enable();
        m->next_fill = (m->next_fill + 1) % MMA_NPER;
    }
    return 0;
}

/* output DMA interrupt (OpenPIC source 1, edge) */
static uint32 hw_handler(struct ExceptionContext *ctx, struct ExecBase *sb, struct mma *m)
{
    int any = 0;

    while (hw_period_done(&m->ring, m->next_done)) {
        m->pending |= 1u << m->next_done;
        m->next_done = (m->next_done + 1) % MMA_NPER;
        m->periods++;
        any = 1;
    }
    if (any)
        IExec->Cause(&m->softint);
    return any;
}

/* ------------------------------------------------------------------ */

static void stop_play(struct mma *m)
{
    if (!m)
        return;
    if (m->playing) {
        hw_dma_stop();
        m->playing = 0;
        IExec->DebugPrintF("[macmini.audio] stop: %ld periods, %ld underruns\n",
                           m->periods, m->underruns);
    }
    if (m->hw_installed) {
        IExec->RemIntServer(I2S0_TX_INTNUM, &m->hwint);
        m->hw_installed = 0;
    }
    hw_ring_free(&m->ring);
    if (m->mixbuf)
        IExec->FreeVec(m->mixbuf);
    m->mixbuf = NULL;
}

static ULONG _AllocAudio(struct AHIsubIFace *Self, struct TagItem *tags, struct AHIAudioCtrlDrv *ac)
{
    struct mma *m;
    int idx;

    if (!hw_ready) {
        hw_init();
        hw_ready = 1;
    }
    m = IExec->AllocVecTags(sizeof *m, AVT_Type, MEMF_SHARED, AVT_ClearWithValue, 0, TAG_DONE);
    ac->ahiac_DriverData = m;
    if (!m)
        return AHISF_ERROR;
    m->ac = ac;
    idx = hw_rate_index(ac->ahiac_MixFreq);
    ac->ahiac_MixFreq = hw_rate(idx);
    m->rate = ac->ahiac_MixFreq;
    IExec->DebugPrintF("[macmini.audio] AllocAudio: %ld Hz, %ld channels, flags %08lx\n",
                       ac->ahiac_MixFreq, (uint32)ac->ahiac_Channels, ac->ahiac_Flags);
    return AHISF_MIXING | AHISF_TIMING | AHISF_KNOWSTEREO;
}

static void _FreeAudio(struct AHIsubIFace *Self, struct AHIAudioCtrlDrv *ac)
{
    struct mma *m = ac ? ac->ahiac_DriverData : NULL;

    if (m) {
        stop_play(m);
        IExec->FreeVec(m);
        ac->ahiac_DriverData = NULL;
    }
}

static void _Disable(struct AHIsubIFace *Self, struct AHIAudioCtrlDrv *ac)
{
    IExec->Disable();
}

static void _Enable(struct AHIsubIFace *Self, struct AHIAudioCtrlDrv *ac)
{
    IExec->Enable();
}

static ULONG _Start(struct AHIsubIFace *Self, ULONG flags, struct AHIAudioCtrlDrv *ac)
{
    struct mma *m = ac->ahiac_DriverData;

    if (!m)
        return AHIE_NOMEM;
    if (!(flags & AHISF_PLAY))
        return AHIE_UNKNOWN;
    stop_play(m);

    m->mixbuf_size = ac->ahiac_BuffSize;
    m->mixbuf = IExec->AllocVecTags(m->mixbuf_size + 16, AVT_Type, MEMF_SHARED, AVT_Alignment, 16,
                                    AVT_ClearWithValue, 0, TAG_DONE);
    if (!m->mixbuf || hw_ring_alloc(&m->ring))
        return AHIE_NOMEM;
    if (hw_set_format(m->rate))
        return AHIE_UNKNOWN;

    m->mix_left = m->mix_pos = 0;
    m->pending = 0;
    m->next_done = m->next_fill = 0;
    m->periods = m->underruns = 0;

    m->softint.is_Node.ln_Type = NT_INTERRUPT;
    m->softint.is_Node.ln_Pri = 32;
    m->softint.is_Node.ln_Name = (STRPTR)"macmini.audio mixer";
    m->softint.is_Data = m;
    m->softint.is_Code = (APTR)soft_handler;

    m->hwint.is_Node.ln_Type = NT_EXTINTERRUPT;
    m->hwint.is_Node.ln_Pri = 0;
    m->hwint.is_Node.ln_Name = (STRPTR)"macmini.audio DMA";
    m->hwint.is_Data = m;
    m->hwint.is_Code = (APTR)hw_handler;
    IExec->AddIntServer(I2S0_TX_INTNUM, &m->hwint);
    m->hw_installed = 1;

    /* the ring starts silent; each completed period is refilled */
    m->playing = 1;
    hw_dma_start(&m->ring);
    hw_outputs_update();
    IExec->DebugPrintF("[macmini.audio] start: %ld Hz, buffer %ld samples (%ld bytes, type %lx)\n",
                       m->rate, ac->ahiac_BuffSamples, ac->ahiac_BuffSize, ac->ahiac_BuffType);
    return AHIE_OK;
}

static ULONG _Update(struct AHIsubIFace *Self, ULONG flags, struct AHIAudioCtrlDrv *ac)
{
    return 0;
}

static ULONG _Stop(struct AHIsubIFace *Self, ULONG flags, struct AHIAudioCtrlDrv *ac)
{
    struct mma *m = ac ? ac->ahiac_DriverData : NULL;

    if (m && (flags & AHISF_PLAY))
        stop_play(m);
    return 0;
}

static ULONG _SetVol(struct AHIsubIFace *Self, UWORD ch, Fixed vol, sposition pan, struct AHIAudioCtrlDrv *ac, ULONG flags)
{
    return AHIS_UNKNOWN;
}

static ULONG _SetFreq(struct AHIsubIFace *Self, UWORD ch, ULONG freq, struct AHIAudioCtrlDrv *ac, ULONG flags)
{
    return AHIS_UNKNOWN;
}

static ULONG _SetSound(struct AHIsubIFace *Self, UWORD ch, UWORD snd, ULONG off, LONG len, struct AHIAudioCtrlDrv *ac, ULONG flags)
{
    return AHIS_UNKNOWN;
}

static ULONG _SetEffect(struct AHIsubIFace *Self, APTR effect, struct AHIAudioCtrlDrv *ac)
{
    return AHIS_UNKNOWN;
}

static ULONG _LoadSound(struct AHIsubIFace *Self, UWORD snd, ULONG type, APTR info, struct AHIAudioCtrlDrv *ac)
{
    return AHIS_UNKNOWN;
}

static ULONG _UnloadSound(struct AHIsubIFace *Self, UWORD snd, struct AHIAudioCtrlDrv *ac)
{
    return AHIS_UNKNOWN;
}

static LONG _GetAttr(struct AHIsubIFace *Self, ULONG attr, LONG arg, LONG def, struct TagItem *tags, struct AHIAudioCtrlDrv *ac)
{
    switch (attr) {
    case AHIDB_Bits:            return 16;
    case AHIDB_Frequencies:     return hw_rates();
    case AHIDB_Frequency:       return hw_rate(arg);
    case AHIDB_Index:           return hw_rate_index(arg);
    case AHIDB_Author:          return (LONG)"Mac mini G4 port";
    case AHIDB_Copyright:       return (LONG)"Freely distributable";
    case AHIDB_Version:         return (LONG)VSTRING;
    case AHIDB_Annotation:      return (LONG)"Mac mini G4 built-in audio (I2S, Toonie DAC).\nPlayback only, 16 bit stereo.";
    case AHIDB_Record:          return FALSE;
    case AHIDB_FullDuplex:      return FALSE;
    case AHIDB_Realtime:        return TRUE;
    case AHIDB_MaxPlaySamples:  return def + MMA_PER_FRAMES;
    case AHIDB_MaxRecordSamples: return 0;
    case AHIDB_MinMonitorVolume:
    case AHIDB_MaxMonitorVolume: return 0;
    case AHIDB_MinInputGain:
    case AHIDB_MaxInputGain:    return 0x10000;
    case AHIDB_MinOutputVolume:
    case AHIDB_MaxOutputVolume: return 0x10000;
    case AHIDB_Inputs:          return 0;
    case AHIDB_Outputs:         return 1;
    case AHIDB_Output:          return (LONG)"Line/Headphone";
    }
    return def;
}

static LONG _HardwareControl(struct AHIsubIFace *Self, ULONG attr, LONG arg, struct AHIAudioCtrlDrv *ac)
{
    switch (attr) {
    case AHIC_OutputVolume_Query:
        return 0x10000;
    case AHIC_Output_Query:
        return 0;
    }
    return FALSE;
}

/* ------------------------------------------------------------------ */
/* library and interfaces */

int32 _start(void)
{
    return RETURN_FAIL;
}

static uint32 _Obtain(struct Interface *Self)  { return Self->Data.RefCount++; }
static uint32 _Release(struct Interface *Self) { return Self->Data.RefCount--; }

static const struct Resident lib_res;

static struct Library *libOpen(struct LibraryManagerInterface *Self, ULONG version)
{
    struct Library *base = Self->Data.LibBase;

    base->lib_OpenCnt++;
    base->lib_Flags &= ~LIBF_DELEXP;
    return base;
}

static APTR libExpunge(struct LibraryManagerInterface *Self)
{
    struct MMABase *base = (struct MMABase *)Self->Data.LibBase;
    APTR seg;

    if (base->lib.lib_OpenCnt) {
        base->lib.lib_Flags |= LIBF_DELEXP;
        return NULL;
    }
    seg = (APTR)base->seglist;
    IExec->Remove((struct Node *)base);
    if (IUtility)
        IExec->DropInterface((struct Interface *)IUtility);
    if (UtilityBase)
        IExec->CloseLibrary(UtilityBase);
    IExec->DeleteLibrary((struct Library *)base);
    return seg;
}

static APTR libClose(struct LibraryManagerInterface *Self)
{
    struct Library *base = Self->Data.LibBase;

    base->lib_OpenCnt--;
    if (base->lib_OpenCnt == 0 && (base->lib_Flags & LIBF_DELEXP))
        return libExpunge(Self);
    return NULL;
}

static struct Library *libInit(struct Library *lb, APTR seglist, struct Interface *exec)
{
    struct MMABase *base = (struct MMABase *)lb;

    IExec = (struct ExecIFace *)exec;
    base->lib.lib_Node.ln_Type = NT_LIBRARY;
    base->lib.lib_Node.ln_Pri = 0;
    base->lib.lib_Node.ln_Name = (STRPTR)lib_res.rt_Name;
    base->lib.lib_Flags = LIBF_SUMUSED | LIBF_CHANGED;
    base->lib.lib_Version = VERSION;
    base->lib.lib_Revision = REVISION;
    base->lib.lib_IdString = (STRPTR)VSTRING;
    base->seglist = (BPTR)seglist;

    UtilityBase = IExec->OpenLibrary("utility.library", 50);
    if (UtilityBase)
        IUtility = (struct UtilityIFace *)IExec->GetInterface(UtilityBase, "main", 1, NULL);
    if (!IUtility) {
        if (UtilityBase)
            IExec->CloseLibrary(UtilityBase);
        return NULL;
    }
    IExec->DebugPrintF("[macmini.audio] %s", VSTRING);
    return (struct Library *)base;
}

static const APTR manager_vectors[] = {
    (APTR)_Obtain, (APTR)_Release, NULL, NULL,
    (APTR)libOpen, (APTR)libClose, (APTR)libExpunge, NULL,
    (APTR)-1
};

static const struct TagItem managerTags[] = {
    { MIT_Name,        (Tag)"__library"     },
    { MIT_VectorTable, (Tag)manager_vectors },
    { MIT_Version,     1                    },
    { TAG_DONE,        0                    }
};

static const APTR main_vectors[] = {
    (APTR)_Obtain, (APTR)_Release, NULL, NULL,
    (APTR)_AllocAudio, (APTR)_FreeAudio, (APTR)_Disable, (APTR)_Enable,
    (APTR)_Start, (APTR)_Update, (APTR)_Stop,
    (APTR)_SetVol, (APTR)_SetFreq, (APTR)_SetSound, (APTR)_SetEffect,
    (APTR)_LoadSound, (APTR)_UnloadSound,
    (APTR)_GetAttr, (APTR)_HardwareControl,
    (APTR)-1
};

static const struct TagItem mainTags[] = {
    { MIT_Name,        (Tag)"main"       },
    { MIT_VectorTable, (Tag)main_vectors },
    { MIT_Version,     1                 },
    { TAG_DONE,        0                 }
};

static const CONST_APTR interfaces[] = { managerTags, mainTags, NULL };

static const struct TagItem createTags[] = {
    { CLT_DataSize,   sizeof(struct MMABase) },
    { CLT_InitFunc,   (Tag)libInit           },
    { CLT_Interfaces, (Tag)interfaces        },
    { TAG_DONE,       0                      }
};

static const struct Resident lib_res __attribute__((used)) = {
    RTC_MATCHWORD,
    (struct Resident *)&lib_res,
    (APTR)(&lib_res + 1),
    RTF_NATIVE | RTF_AUTOINIT,
    VERSION,
    NT_LIBRARY,
    0,
    "macmini.audio",
    VSTRING,
    (APTR)createTags
};

static const char verstag[] __attribute__((used)) = "\0$VER: " VSTRING;

#include <vc4/sound/vchiqsoundbasedevice.h>
#include <circle/sound/pwmsoundbasedevice.h>
#include <circle/bcm2835.h>
#include <circle/synchronize.h>
#include "minimp3.h"
// XDOS override of the base music host (Claude 2026-11-23, user 23:36/23:44):
//  - every queued PCM block goes to the spectrum analyzer (xdos_audio_viz.cpp);
//  - a third source besides WAV/MP3 files: an MP3 *stream* whose bytes an app writes
//    into a lock-free ring (xdos_stream_* below; internet radio).
extern "C" void xdos_audio_analyze(const unsigned char *data,unsigned bytes,unsigned channels);
extern "C" int xdos_v2_slot_of(const void *address);
// 0192: XAPP slot that started the current sound (file, stream or PCM), -1 = kernel/none.
// Visualizers only move for their own app (user 23:20: MP3 player and radio bars moved together).
volatile int xdosAudioOwner=-1;
extern "C" int xdos_audio_owner(void) { return xdosAudioOwner; }
// 0194 (user 23:30: MP3 Player STOP also stopped Internet Radio): one app may not control
// another app's sound. A caller (XAPP slot, -1 = kernel) may stop/switch/feed the sound only
// when it started it, when nothing owns it, or when the caller is the kernel.
// 0195 (user 23:43 "B 系統做"): when a play request is refused because another app has the
// sound, the system says so on the desktop (posted by the kernel loop on core 0).
extern "C" const char *xdos_v2_name_of(int slot);
char audioBusyText[80];
volatile bool audioBusyPending;
void AudioBusyNotice()
{
    const char *name=xdosAudioOwner>=0 ? xdos_v2_name_of(xdosAudioOwner) : "";
    snprintf(audioBusyText,sizeof audioBusyText,"Sound is in use by %s",name[0] ? name : "another app");
    audioBusyPending=true;
}
bool AudioOwnedByOther(const void *caller)
{
    const int slot=xdos_v2_slot_of(caller);
    // An owner whose app has closed owns nothing any more.
    return slot>=0 && xdosAudioOwner>=0 && slot!=xdosAudioOwner && XappV2Runtime::Running(xdosAudioOwner);
}

namespace {
CVCHIQDevice *musicGpu;
CInterruptSystem *musicInterrupt;
CVCHIQSoundBaseDevice *musicHdmi;
CPWMSoundBaseDevice *musicAnalog;
CSoundBaseDevice *musicOutput;
FIL musicFile;
unsigned musicRemaining, musicFrameBytes;
bool musicDraining;
bool musicTailPending;
unsigned musicTailStarted;
bool musicFileOpen;
bool musicFault;
bool musicIsMp3;
bool musicMp3Done;
bool musicIsStream;                       // MP3 bytes from the stream ring, not a file
bool streamRaw;                           // 0171: the ring holds 44.1 kHz stereo s16 PCM (Doom), not MP3
volatile bool streamRawNext;              // set by xdos_pcm_open(), taken when the stream starts
constexpr unsigned StreamRingBytes=256*1024, StreamPrebuffer=48*1024;
alignas(32) unsigned char streamRing[StreamRingBytes];
volatile unsigned streamHead, streamTail;  // producer: any core (app); consumer: core 0
volatile int streamRequest;               // 0 none, 1 HDMI, 2 3.5 mm, -1 stop
volatile int streamState;                 // 0 idle, 1 buffering, 2 playing, -1 error
volatile unsigned streamUnderruns;
unsigned StreamFill() { return streamHead-streamTail; }
unsigned StreamRead(unsigned char *out,unsigned max)
{
    const unsigned head=streamHead;
    __sync_synchronize();
    unsigned n=head-streamTail;
    if (n>max) n=max;
    for (unsigned i=0;i<n;++i) out[i]=streamRing[(streamTail+i)%StreamRingBytes];
    __sync_synchronize();
    streamTail+=n;
    return n;
}
mp3dec_t musicDecoder;
unsigned musicInputStart,musicInputEnd,musicPcmOffset,musicPcmBytes;
alignas(32) unsigned char musicInput[16384];
alignas(32) mp3d_sample_t musicPcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
alignas(32) s16 musicAttenuated[MINIMP3_MAX_SAMPLES_PER_FRAME];

class MonitoredPwm : public CPWMSoundBaseDevice {
public:
    using CPWMSoundBaseDevice::CPWMSoundBaseDevice;
    volatile unsigned firstOnly=0, secondOnly=0, both=0, chunks=0;
    unsigned control=0, status=0, dma=0, gpio=0, range0=0, range1=0;

    void ResetCapture()
    {
        firstOnly=secondOnly=both=chunks=0;
        control=status=dma=gpio=range0=range1=0;
    }

    void CaptureRegisters()
    {
        PeripheralEntry();
        control=read32(ARM_PWM_CTL);
        status=read32(ARM_PWM_STA);
        dma=read32(ARM_PWM_DMAC);
        gpio=read32(ARM_GPIO_GPFSEL4);
        range0=read32(ARM_PWM_RNG1);
        range1=read32(ARM_PWM_RNG2);
        PeripheralExit();
    }

protected:
    unsigned GetChunk(u32 *buffer,unsigned requested) override
    {
        const unsigned words=CPWMSoundBaseDevice::GetChunk(buffer,requested);
        const unsigned center=GetRange()/2;
        unsigned first=0, second=0, two=0;
        for (unsigned i=0;i+1<words;i+=2) {
            const bool a=buffer[i]+2<center || buffer[i]>center+2;
            const bool b=buffer[i+1]+2<center || buffer[i+1]>center+2;
            if (a && b) ++two;
            else if (a) ++first;
            else if (b) ++second;
        }
        firstOnly+=first;
        secondOnly+=second;
        both+=two;
        ++chunks;
        return words;
    }
};
alignas(32) unsigned char musicBuffer[4096];

unsigned WaveU16(const unsigned char *p)
{
    return unsigned(p[0]) | unsigned(p[1])<<8;
}

unsigned WaveU32(const unsigned char *p)
{
    return WaveU16(p) | WaveU16(p+2)<<16;
}

bool WaveRead(void *buffer, unsigned bytes)
{
    UINT read=0;
    return f_read(&musicFile,buffer,bytes,&read)==FR_OK && read==bytes;
}

bool WaveFormat(unsigned &rate,unsigned &channels)
{
    unsigned char header[16];
    if (!WaveRead(header,12) || memcmp(header,"RIFF",4) || memcmp(header+8,"WAVE",4))
        return false;
    const uint64_t limit=uint64_t(WaveU32(header+4))+8;
    if (limit>f_size(&musicFile)) return false;
    while (uint64_t(f_tell(&musicFile))+8<=limit && WaveRead(header,8)) {
        const unsigned length=WaveU32(header+4);
        const uint64_t end=uint64_t(f_tell(&musicFile))+length+(length&1);
        if (end>limit) return false;
        if (!memcmp(header,"fmt ",4)) {
            if (length<16 || !WaveRead(header,16) || WaveU16(header)!=1) return false;
            channels=WaveU16(header+2);
            rate=WaveU32(header+4);
            if ((channels!=1 && channels!=2) || rate!=44100 ||
                WaveU16(header+12)!=channels*2 || WaveU16(header+14)!=16 ||
                WaveU32(header+8)!=rate*channels*2) return false;
        } else if (!memcmp(header,"data",4)) {
            if (!channels || !length || length%(2*channels)) return false;
            musicRemaining=length;
            musicFrameBytes=2*channels;
            return true;
        }
        if (f_lseek(&musicFile,static_cast<FSIZE_t>(end))!=FR_OK) return false;
    }
    return false;
}

const char *musicLastMp3Why="no MP3 frame found in the first data";   // 0186
unsigned mp3DiagCalls,mp3DiagZero,mp3DiagDrops,mp3DiagBytes;           // 0189 decoder counters
mp3dec_frame_info_t mp3DiagInfo;
bool DecodeMusicFrame(unsigned &channels)
{
    musicPcmOffset=musicPcmBytes=0;
    if (musicIsStream && streamRaw) {   // 0171: raw PCM, whole stereo frames only
        unsigned n=StreamFill()&~3u;
        if (n>sizeof musicPcm) n=sizeof musicPcm&~3u;
        if (!n) { if (streamState==2) ++streamUnderruns; return true; }
        musicPcmBytes=StreamRead(reinterpret_cast<unsigned char *>(musicPcm),n);
        return true;
    }
    while (!musicMp3Done) {
        unsigned available=musicInputEnd-musicInputStart;
        if (musicIsStream) {
            if (available<4096) {
                memmove(musicInput,musicInput+musicInputStart,available);
                musicInputStart=0;
                available+=StreamRead(musicInput+available,sizeof musicInput-available);
                musicInputEnd=available;
            }
            // Starved: play nothing this round, keep the stream open (not "done").
            if (available<2048) { if (streamState==2) ++streamUnderruns; return true; }
        } else
        if (available<4096 && f_tell(&musicFile)<f_size(&musicFile)) {
            memmove(musicInput,musicInput+musicInputStart,available);
            musicInputStart=0;
            UINT got=0;
            if (f_read(&musicFile,musicInput+available,sizeof musicInput-available,&got)!=FR_OK)
                return false;
            available+=got;
            musicInputEnd=available;
        }
        if (!available) { musicMp3Done=true; return true; }
        mp3dec_frame_info_t info{};
        const int frames=mp3dec_decode_frame(&musicDecoder,musicInput+musicInputStart,
                                            available,musicPcm,&info);
        ++mp3DiagCalls; mp3DiagInfo=info;
        if (!frames) ++mp3DiagZero;
        if (info.frame_bytes>0) mp3DiagBytes+=unsigned(info.frame_bytes);
        if (info.frame_bytes<=0 || unsigned(info.frame_bytes)>available) {
            if (musicIsStream) {   // no frame sync in this data: drop it, keep the tail
                ++mp3DiagDrops;
                musicInputStart+=available>1024 ? available-1024 : available;
                return true;
            }
            musicMp3Done=true;
            return true;
        }
        musicInputStart+=info.frame_bytes;
        if (!frames) continue;
        if (info.hz!=44100 || (info.channels!=1 && info.channels!=2) ||
            (channels && unsigned(info.channels)!=channels)) {
            static char why[48];
            snprintf(why,sizeof why,"MP3 is %d Hz, %d channel(s); needs 44100 Hz",info.hz,info.channels);
            musicLastMp3Why=why;
            return false;
        }
        channels=info.channels;
        musicPcmBytes=unsigned(frames)*channels*sizeof(mp3d_sample_t);
        return true;
    }
    return true;
}

bool PrepareMusicMp3(unsigned &channels)
{
    unsigned char tag[10];
    if (!WaveRead(tag,sizeof tag)) return false;
    unsigned start=0;
    if (!memcmp(tag,"ID3",3)) {
        for (unsigned i=6;i<10;++i) {
            if (tag[i]&128) return false;
            start=(start<<7)|tag[i];
        }
        start+=sizeof tag;
        if (tag[3]==4 && (tag[5]&16)) start+=10;
    }
    if (start>=f_size(&musicFile) || f_lseek(&musicFile,start)!=FR_OK) return false;
    mp3dec_init(&musicDecoder);
    musicInputStart=musicInputEnd=0;
    musicMp3Done=false;
    return DecodeMusicFrame(channels) && channels;
}

void StopMusic()
{
    if (!musicOutput) return;
    if (musicOutput->IsActive()) musicOutput->Cancel();
    musicDraining=true;
    musicRemaining=0;
}

bool WriteMusicSamples(const unsigned char *data,unsigned bytes)
{
    xdos_audio_analyze(data,bytes,musicFrameBytes/2);
    if (musicOutput==musicAnalog) {
        for (unsigned i=0;i<bytes/2;++i)
            musicAttenuated[i]=static_cast<s16>(WaveU16(data+i*2))/8;
        return musicOutput->Write(musicAttenuated,bytes)==int(bytes);
    }
    return musicOutput->Write(data,bytes)==int(bytes);
}

bool FillMusicQueue()
{
    const unsigned freeFrames=musicOutput->GetQueueSizeFrames()-musicOutput->GetQueueFramesAvail();
    unsigned bytes=freeFrames*musicFrameBytes;
    if (musicIsMp3 && !musicDraining) {
        if (bytes<musicFrameBytes) return true;
        unsigned channels=musicFrameBytes/2;
        if (musicPcmOffset==musicPcmBytes && !DecodeMusicFrame(channels)) return false;
        const unsigned pending=musicPcmBytes-musicPcmOffset;
        if (bytes>pending) bytes=pending;
        if (!bytes) return true;
        const auto *pcm=reinterpret_cast<const unsigned char *>(musicPcm);
        if (!WriteMusicSamples(pcm+musicPcmOffset,bytes)) return false;
        musicPcmOffset+=bytes;
        return true;
    }
    if (bytes>sizeof musicBuffer) bytes=sizeof musicBuffer;
    if (bytes>musicRemaining) bytes=musicRemaining;
    if (!bytes) return true;
    if (!WaveRead(musicBuffer,bytes) || !WriteMusicSamples(musicBuffer,bytes)) return false;
    musicRemaining-=bytes;
    return true;
}

bool StartMusic(const char *path,TVCHIQSoundDestination destination)
{
    const bool analog=destination==VCHIQSoundDestinationHeadphones;
    if ((analog ? !musicInterrupt : !musicGpu) || musicFileOpen || (musicFault && !analog) || !path)
        return false;
    const size_t length=strlen(path);
    if (length<5 || length>191) return false;
    musicIsStream=false;
    musicIsMp3=!strcasecmp(path+length-4,".mp3");
    if (!musicIsMp3 && strcasecmp(path+length-4,".wav")) return false;
    char filename[208]="SD:/XDOS/INBOX/";
    if (!strncasecmp(path,"SD:/",4)) filename[0]=0;
    else if (path[0]=='/') strcpy(filename,"SD:");
    strcat(filename,path);
    if (f_open(&musicFile,filename,FA_READ)!=FR_OK) return false;
    unsigned rate=44100,channels=0;
    if (!(musicIsMp3 ? PrepareMusicMp3(channels) : WaveFormat(rate,channels))) {
        f_close(&musicFile);
        return false;
    }
    musicFrameBytes=channels*2;
    musicOutput=analog ? static_cast<CSoundBaseDevice *>(musicAnalog)
                       : static_cast<CSoundBaseDevice *>(musicHdmi);
    if (!musicOutput) {
        if (analog) musicOutput=new MonitoredPwm(musicInterrupt,rate,2048);
        else musicOutput=new CVCHIQSoundBaseDevice(musicGpu,rate,2048,destination);
        if (!musicOutput->AllocateQueue(160)) {
            delete musicOutput;
            musicOutput=nullptr;
            f_close(&musicFile);
            return false;
        }
        if (analog) musicAnalog=static_cast<CPWMSoundBaseDevice *>(musicOutput);
        else musicHdmi=static_cast<CVCHIQSoundBaseDevice *>(musicOutput);
    }
    musicOutput->SetWriteFormat(SoundFormatSigned16,channels);
    auto *probe=analog ? static_cast<MonitoredPwm *>(musicAnalog) : nullptr;
    if (probe) probe->ResetCapture();
    musicFileOpen=true;
    musicDraining=false;
    musicTailPending=false;
    if (FillMusicQueue()) {
        if (musicOutput->Start()) {
            if (probe) probe->CaptureRegisters();
            if (!analog) musicHdmi->SetControl(-1800,destination);
            return true;
        }
        if (!analog) musicFault=true;
    }
    StopMusic();
    return false;
}

// 0192 (user 23:20: switching 3.5 mm -> HDMI while an MP3 plays failed, needed a second
// press): a play request while a *file* plays stops it and starts the new one as soon as the
// old output has drained (PollMusic). Streams (radio, games) are not replaced.
char pendingMusicPath[200];
int pendingMusicDest=-1;
int pendingStreamDest=-1;   // 0193: switch a running stream to the other output, keep its buffer
bool StreamActive() { return streamRequest>0 || (musicFileOpen && musicIsStream) || pendingStreamDest>=0; }   // 0194
bool RequestMusic(const char *path,TVCHIQSoundDestination destination,const void *caller)
{
    if (!path) return false;
    if (((musicFileOpen && musicIsStream) || StreamActive()) ||              // a stream (radio, game) has the audio
        (musicFileOpen && AudioOwnedByOther(caller))) {                     // 0194: another app's song
        if (AudioOwnedByOther(caller)) AudioBusyNotice();
        return false;
    }
    xdosAudioOwner=xdos_v2_slot_of(caller);
    if (!musicFileOpen) return StartMusic(path,destination);
    if (strlen(path)>=sizeof pendingMusicPath) return false;
    strcpy(pendingMusicPath,path);
    pendingMusicDest=int(destination);
    StopMusic();
    return true;
}

bool StartMusicStream(TVCHIQSoundDestination destination)
{
    const bool analog=destination==VCHIQSoundDestinationHeadphones;
    // 0186: every refusal is logged once (radio stayed at "Buffering", stream state -1).
    auto refuse=[&](const char *why) {
        CLogger::Get()->Write("STREAM",LogWarning,"start refused (%s, %s): %s",
                              analog ? "jack" : "hdmi",streamRawNext ? "pcm" : "mp3",why);
        return false;
    };
    if (analog ? !musicInterrupt : !musicGpu) return refuse("no audio device");
    if (musicFileOpen) return refuse("a source is still open");
    if (musicFault && !analog) return refuse("HDMI audio failed earlier");
    musicIsMp3=true;
    musicIsStream=true;
    streamRaw=streamRawNext;   // 0171
    mp3dec_init(&musicDecoder);
    musicInputStart=musicInputEnd=0;
    musicMp3Done=false;
    unsigned channels=streamRaw ? 2 : 0;
    if (streamRaw) musicPcmOffset=musicPcmBytes=0;
    unsigned char peek[8];   // 0188: first stream bytes for the refusal log
    const unsigned fillAtStart=StreamFill();
    const unsigned tailAtStart=streamTail;
    mp3DiagCalls=mp3DiagZero=mp3DiagDrops=mp3DiagBytes=0;
    for (unsigned i=0;i<8;++i) peek[i]=streamRing[(streamTail+i)%StreamRingBytes];
    for (int tries=0;tries<8 && !channels;++tries)
        if (!DecodeMusicFrame(channels)) break;
    if (!channels) {
        musicIsStream=false;
        CLogger::Get()->Write("STREAM",LogWarning,"fill %u, now %u; first bytes %02X %02X %02X %02X %02X %02X %02X %02X",
                              fillAtStart,StreamFill(),peek[0],peek[1],peek[2],peek[3],peek[4],peek[5],peek[6],peek[7]);
        {   // 0190: where are the frame headers in the first 8 KB? (418-byte frames expected)
            CString list;
            unsigned found=0;
            for (unsigned i=0;i+1<8192 && i+1<fillAtStart && found<24;++i) {
                const unsigned char a=streamRing[(tailAtStart+i)%StreamRingBytes];
                const unsigned char b=streamRing[(tailAtStart+i+1)%StreamRingBytes];
                if (a==0xFF && (b&0xFE)==0xFA) { CString one; one.Format(" %u",i); list.Append((const char *)one); ++found; }
            }
            CLogger::Get()->Write("STREAM",LogWarning,"headers at%s",(const char *)list);
            CString around;
            for (unsigned i=4088;i<4104 && i<fillAtStart;++i) {
                CString one; one.Format(" %02X",streamRing[(tailAtStart+i)%StreamRingBytes]); around.Append((const char *)one);
            }
            CLogger::Get()->Write("STREAM",LogWarning,"bytes 4088..4103:%s",(const char *)around);
        }
        CLogger::Get()->Write("STREAM",LogWarning,"mp3: %u calls, %u without samples, %u drops, %u frame bytes; "
                              "last frame_bytes %d hz %d ch %d layer %d kbps %d",mp3DiagCalls,mp3DiagZero,mp3DiagDrops,
                              mp3DiagBytes,mp3DiagInfo.frame_bytes,mp3DiagInfo.hz,mp3DiagInfo.channels,
                              mp3DiagInfo.layer,mp3DiagInfo.bitrate_kbps);
        return refuse(musicLastMp3Why);
    }
    musicFrameBytes=channels*2;
    musicOutput=analog ? static_cast<CSoundBaseDevice *>(musicAnalog)
                       : static_cast<CSoundBaseDevice *>(musicHdmi);
    if (!musicOutput) {
        if (analog) musicOutput=new MonitoredPwm(musicInterrupt,44100,2048);
        else musicOutput=new CVCHIQSoundBaseDevice(musicGpu,44100,2048,destination);
        if (!musicOutput->AllocateQueue(160)) {
            delete musicOutput;
            musicOutput=nullptr;
            musicIsStream=false;
            return refuse("no memory for the sound queue");
        }
        if (analog) musicAnalog=static_cast<CPWMSoundBaseDevice *>(musicOutput);
        else musicHdmi=static_cast<CVCHIQSoundBaseDevice *>(musicOutput);
    }
    musicOutput->SetWriteFormat(SoundFormatSigned16,channels);
    musicFileOpen=true;   // "a source is open" (no FIL for a stream)
    musicDraining=false;
    musicTailPending=false;
    if (FillMusicQueue() && musicOutput->Start()) {
        if (!analog) musicHdmi->SetControl(-1800,destination);
        return true;
    }
    if (!analog) musicFault=true;
    StopMusic();
    return refuse(musicOutput->IsActive() ? "output still active (start failed)" : "output did not start");
}

void PollStream()
{
    const int request=streamRequest;
    if (request<0) {
        streamRequest=0;
        if (musicIsStream && musicFileOpen) StopMusic();
        streamState=0;
    } else if (request>0 && !musicFileOpen) {
        streamState=1;
        if (StreamFill()>=(streamRawNext ? 4096u : StreamPrebuffer)) {   // 0171: short start for game sound
            streamRequest=0;
            streamState=StartMusicStream(request==2 ? VCHIQSoundDestinationHeadphones
                                                    : VCHIQSoundDestinationHDMI) ? 2 : -1;
        }
    }
}

void PollMusic()
{
    PollStream();
    if (!musicFileOpen) {
        if (pendingStreamDest>=0) {   // 0193: old output drained; same ring, new output
            const auto dest=TVCHIQSoundDestination(pendingStreamDest);
            pendingStreamDest=-1;
            streamState=StartMusicStream(dest) ? 2 : -1;
            return;
        }
        if (pendingMusicDest>=0) {   // 0192: the old output has stopped; start the new song
            const auto dest=TVCHIQSoundDestination(pendingMusicDest);
            pendingMusicDest=-1;
            StartMusic(pendingMusicPath,dest);
        }
        return;
    }
    if (!musicDraining && musicOutput->IsActive()) {
        if (!FillMusicQueue()) StopMusic();
        else if ((musicIsMp3 ? musicMp3Done && musicPcmOffset==musicPcmBytes : !musicRemaining) &&
                 !musicOutput->GetQueueFramesAvail()) {
            // The firmware still owns chunks already sent over VCHIQ.
            static constexpr unsigned tailUs=180000;
            if (!musicTailPending) { musicTailPending=true; musicTailStarted=vc4_clock_us(); }
            if (vc4_clock_us()-musicTailStarted<tailUs) return;
            StopMusic();
        }
        return;
    }
    if (!musicOutput->IsActive()) {
        musicOutput->Flush();
        if (!musicIsStream) f_close(&musicFile);
        musicIsStream=false;
        musicFileOpen=false;
        if (streamState==2) streamState=0;
    }
}
}

// Internet radio / MP3 stream API for XAPPs (any core; core 0 does the audio).
extern "C" int xdos_stream_open(int jack)        // drop old data, start buffering
{
    if (musicFileOpen && !musicIsStream) {   // a file is playing
        if (AudioOwnedByOther(__builtin_return_address(0))) AudioBusyNotice();
        return -1;
    }
    if (StreamActive() && AudioOwnedByOther(__builtin_return_address(0))) { AudioBusyNotice(); return -1; }   // 0194/0195
    xdosAudioOwner=xdos_v2_slot_of(__builtin_return_address(0));   // 0192
    streamTail=streamHead;
    streamUnderruns=0;
    streamRawNext=false;
    __sync_synchronize();
    streamRequest=jack ? 2 : 1;
    streamState=1;
    return 0;
}
// 0171: like xdos_stream_open(), but the app writes 44.1 kHz stereo signed 16-bit PCM itself
// (games: Doom mixes its sound effects); playback starts after 4 KB (about 23 ms).
extern "C" int xdos_pcm_open(int jack)
{
    if (musicFileOpen && !musicIsStream) return -1;   // a file is playing
    if (musicFileOpen && musicIsStream) return -1;    // another stream (radio) is playing
    if (StreamActive() && AudioOwnedByOther(__builtin_return_address(0))) { AudioBusyNotice(); return -1; }   // 0194/0195
    xdosAudioOwner=xdos_v2_slot_of(__builtin_return_address(0));   // 0192
    streamTail=streamHead;
    streamUnderruns=0;
    streamRawNext=true;
    __sync_synchronize();
    streamRequest=jack ? 2 : 1;
    streamState=1;
    return 0;
}
extern "C" int xdos_stream_space(void) { return int(StreamRingBytes-(streamHead-streamTail))-1; }
extern "C" int xdos_stream_write(const void *data,int bytes)
{
    if (!data || bytes<=0) return 0;
    if (AudioOwnedByOther(__builtin_return_address(0))) return 0;   // 0194: not this app's stream
    const int room=xdos_stream_space();
    const unsigned n=unsigned(bytes<room ? bytes : room);
    const auto *in=static_cast<const unsigned char *>(data);
    const unsigned head=streamHead;
    for (unsigned i=0;i<n;++i) streamRing[(head+i)%StreamRingBytes]=in[i];
    __sync_synchronize();
    streamHead=head+n;
    return int(n);
}
extern "C" void xdos_stream_close(void)
{
    if (AudioOwnedByOther(__builtin_return_address(0))) return;   // 0194: only the owner closes
    if (!StreamActive()) return;                                  // nothing of ours to close (a file may play)
    streamRequest=-1;
    pendingStreamDest=-1;
}
// 0193 (user 23:25): change the output of the running stream (1 = 3.5 mm jack, 0 = HDMI)
// without dropping what is buffered. Before playback has started it only changes the
// requested output. 0 = done or queued, -1 = no stream.
extern "C" int xdos_stream_output(int jack)
{
    const auto dest=jack ? VCHIQSoundDestinationHeadphones : VCHIQSoundDestinationHDMI;
    if (streamRequest>0) {   // still buffering
        if (AudioOwnedByOther(__builtin_return_address(0))) return -1;
        streamRequest=jack ? 2 : 1;
        return 0;
    }
    if (!(musicFileOpen && musicIsStream)) return -1;
    if (AudioOwnedByOther(__builtin_return_address(0))) return -1;   // 0194
    if ((musicOutput==musicAnalog)==bool(jack)) return 0;            // already there
    xdosAudioOwner=xdos_v2_slot_of(__builtin_return_address(0));
    pendingStreamDest=int(dest);
    StopMusic();   // PollMusic restarts on the new output once the old one has drained
    return 0;
}
// 0 idle, 1 buffering, 2 playing, -1 error; *fill = buffered bytes, *underruns.
extern "C" int xdos_stream_status(unsigned *fill,unsigned *underruns)
{
    if (AudioOwnedByOther(__builtin_return_address(0))) {   // 0194: another app's stream is not ours
        if (fill) *fill=0;
        if (underruns) *underruns=0;
        return 0;
    }
    if (fill) *fill=streamHead-streamTail;
    if (underruns) *underruns=streamUnderruns;
    return streamState;
}

void ReportMusicAudio(XdosCommandReply reply)
{
    if (musicAnalog) {
        const auto *probe=static_cast<const MonitoredPwm *>(musicAnalog);
        CString line;
        line.Format("@XDOS AUDIO pwm_ctl=%08x pwm_sta=%08x dmac=%08x gpio40_fsel=%u gpio41_fsel=%u range=%u/%u\r\n",
                    probe->control,probe->status,probe->dma,probe->gpio&7,(probe->gpio>>3)&7,
                    probe->range0,probe->range1);
        reply.Write(line);
        line.Format("@XDOS AUDIO chunks=%u fifo0_only=%u fifo1_only=%u both=%u swap_channels=%u\r\n",
                    unsigned(probe->chunks),unsigned(probe->firstOnly),unsigned(probe->secondOnly),
                    unsigned(probe->both),unsigned(musicAnalog->AreChannelsSwapped()));
        reply.Write(line);
    }
    reply.Write("@XDOS OK\r\n");
}

// 0189 MP3TEST <file>: decode up to 256 KB of an MP3 file with the kernel decoder (own decoder
// state, no audio output) and report how many frames gave samples. Checks the decoder itself
// when a stream is refused with "no MP3 frame found". / 檢查核心 MP3 解碼器。
extern "C" void xdos_mp3_selftest(const char *path, char *out, unsigned size)
{
    FIL file;
    if (!out || !size) return;
    if (f_open(&file, path, FA_READ) != FR_OK) { snprintf(out, size, "MP3TEST: cannot open %s", path); return; }
    const unsigned max = 256 * 1024;
    auto *data = new unsigned char[max];
    auto *dec = new mp3dec_t;
    auto *pcm = new mp3d_sample_t[MINIMP3_MAX_SAMPLES_PER_FRAME];
    UINT got = 0;
    if (!data || !dec || !pcm || f_read(&file, data, max, &got) != FR_OK) got = 0;
    f_close(&file);
    mp3dec_init(dec);
    unsigned pos = 0, calls = 0, withSamples = 0, zero = 0, bad = 0;
    long long sum = 0;
    mp3dec_frame_info_t info{}, first{};
    const unsigned startUs = CTimer::GetClockTicks();
    while (pos + 4 < got && calls < 2000) {
        info = mp3dec_frame_info_t{};
        const int n = mp3dec_decode_frame(dec, data + pos, int(got - pos), pcm, &info);
        ++calls;
        if (info.frame_bytes <= 0) { ++bad; break; }
        pos += unsigned(info.frame_bytes);
        if (n > 0) {
            if (!withSamples++) first = info;
            for (int i = 0; i < n * info.channels; i += 97) sum += pcm[i] < 0 ? -pcm[i] : pcm[i];
        } else ++zero;
    }
    const unsigned us = CTimer::GetClockTicks() - startUs;
    int n0 = snprintf(out, size, "MP3TEST %s: %u bytes, %u calls, %u frames with samples, %u without, %u bad; "
             "first %d Hz %d ch layer %d %d kbps; sample sum %ld; %u us",
             path, unsigned(got), calls, withSamples, zero, bad, first.hz, first.channels, first.layer,
             first.bitrate_kbps, long(sum), us);
    // Phase 2: the stream path itself (global decoder, ring, DecodeMusicFrame), no audio output.
    if (!musicFileOpen && n0 > 0 && unsigned(n0) < size) {
        unsigned skip = 0;
        while (skip + 1 < got && !(data[skip] == 0xFF && (data[skip + 1] & 0xE0) == 0xE0)) ++skip;
        skip += 1000;   // start mid-stream like a radio, then the next frame header
        while (skip + 1 < got && !(data[skip] == 0xFF && (data[skip + 1] & 0xE0) == 0xE0)) ++skip;
        streamTail = streamHead;
        const unsigned feed = got - skip < 60000 ? got - skip : 60000;
        xdos_stream_write(data + skip, int(feed));
        musicIsMp3 = true; musicIsStream = true; streamRaw = false;
        mp3dec_init(&musicDecoder);
        musicInputStart = musicInputEnd = 0; musicMp3Done = false;
        mp3DiagCalls = mp3DiagZero = mp3DiagDrops = mp3DiagBytes = 0;
        unsigned channels = 0;
        for (int tries = 0; tries < 8 && !channels; ++tries)
            if (!DecodeMusicFrame(channels)) break;
        snprintf(out + n0, size - unsigned(n0), "\r\nMP3TEST stream path: fed %u from offset %u, channels %u, "
                 "left %u; %u calls, %u without samples, %u drops; last fb %d hz %d",
                 feed, skip, channels, StreamFill(), mp3DiagCalls, mp3DiagZero, mp3DiagDrops,
                 mp3DiagInfo.frame_bytes, mp3DiagInfo.hz);
        musicIsStream = false; musicIsMp3 = false; musicPcmOffset = musicPcmBytes = 0;
        streamTail = streamHead;
    }
    delete[] pcm; delete dec; delete[] data;
}

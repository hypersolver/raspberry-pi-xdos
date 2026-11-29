/* XD OS ARM32 V0.4 — bounded HTTP fetch task.
 * Network I/O is exclusively inside this Circle scheduler task.
 * 0125 (user 2026-11-25 22:23 "https 是否還沒做"): https:// through the kernel TLS client
 * (mbedTLS, xdos_tls_api.h), any :port, and up to 4 redirects (Location:).
 * 0125：支援 https://（核心的 mbedTLS）、自訂連接埠，以及最多 4 次轉址。
 */
#include <circle/net/netsubsystem.h>
#include "desktop.h"
#include <circle/net/dnsclient.h>
#include <circle/net/ipaddress.h>
#include <circle/net/socket.h>
#include <circle/net/in.h>
#include <circle/netdevice.h>
#include <circle/timer.h>
#include <circle/string.h>
#include <circle/sched/scheduler.h>
#include <string.h>
#include "xdos_tls_api.h"

namespace {
enum { MAX_BODY = 48*1024, MAX_RAW = 56*1024, HEADER_MAX = 4096,
       TOTAL_TIMEOUT_SEC = 30, READ_IDLE_TIMEOUT_SEC = 8, MAX_REDIRECTS = 4 };
static u8 raw[MAX_RAW];
static u8 body[MAX_BODY+1];

static bool ParseURL(const char *url,char *host,unsigned hostSize,
                     char *path,unsigned pathSize,unsigned &port,bool &tls)
{
    const char *p=url;
    tls=false;port=80;
    if (!strncmp(p,"https://",8)) {p+=8;tls=true;port=443;}
    else if (!strncmp(p,"http://",7)) p+=7;
    if (!*p) return false;
    const char *start=p;
    while (*p && *p!='/' && *p!=':' && *p!='?' && *p!='#') p++;
    unsigned n=(unsigned)(p-start);
    if (!n||n>=hostSize)return false;
    memcpy(host,start,n);host[n]=0;
    if (*p==':') {                       // host:port
        unsigned value=0,digits=0;
        for (++p;*p>='0'&&*p<='9';++p) {value=value*10+unsigned(*p-'0');if(++digits>5)return false;}
        if (!digits||!value||value>65535) return false;
        port=value;
    }
    if (*p=='/') {
        unsigned x=0;while(p[x]&&p[x]!='#')x++;
        if(x>=pathSize)return false;
        memcpy(path,p,x);path[x]=0;
    }else if(*p=='?'){
        unsigned x=0;while(p[x]&&p[x]!='#')x++;
        if(x+1>=pathSize)return false;
        path[0]='/';memcpy(path+1,p,x);path[x+1]=0;
    }else{path[0]='/';path[1]=0;}
    return true;
}
static bool StartsCase(const char *p,const char *q)
{
    while(*q){char a=*p++,b=*q++;
        if(a>='A'&&a<='Z')a+=32;
        if(b>='A'&&b<='Z')b+=32;
        if(a!=b)return false;
    }
    return true;
}
static int HeaderEnd(const u8 *p,unsigned n)
{
    for(unsigned i=0;i+3<n;i++)
        if(p[i]=='\r'&&p[i+1]=='\n'&&p[i+2]=='\r'&&p[i+3]=='\n')return (int)(i+4);
    for(unsigned i=0;i+1<n;i++)
        if(p[i]=='\n'&&p[i+1]=='\n')return (int)(i+2);
    return -1;
}
struct HeaderInfo {unsigned length;bool hasLength;bool chunked;int code;char location[256];};
static bool ParseHeader(const u8 *data,unsigned n,HeaderInfo &out)
{
    if(n>=HEADER_MAX)return false;
    char h[HEADER_MAX+1];memcpy(h,data,n);h[n]=0;
    const char *p=h;
    if(strncmp(p,"HTTP/",5))return false;
    const char *space=strchr(p,' ');
    if(!space)return false;
    out.code=0;
    for(unsigned i=1;i<=3;i++){
        char c=space[i];if(c<'0'||c>'9')return false;
        out.code=out.code*10+c-'0';
    }
    out.length=0;out.hasLength=false;out.chunked=false;out.location[0]=0;
    while(*p){
        const char *e=strchr(p,'\n');if(!e)break;
        unsigned ln=(unsigned)(e-p);
        if(ln && p[ln-1]=='\r')ln--;
        if(ln>=15 && StartsCase(p,"content-length:")){
            const char *v=p+15;while(*v==' '||*v=='\t')v++;
            unsigned length=0;unsigned digits=0;
            while(*v>='0'&&*v<='9'){
                if(length>MAX_RAW){return false;}
                length=length*10+(unsigned)(*v++-'0');digits++;
            }
            if(digits){out.hasLength=true;out.length=length;}
        }
        if(ln>=9 && StartsCase(p,"location:")){
            const char *v=p+9;while(*v==' '||*v=='\t')v++;
            unsigned x=0;while(v+x<p+ln && x+1<sizeof out.location){out.location[x]=v[x];x++;}
            out.location[x]=0;
        }
        if(ln>=18 && StartsCase(p,"transfer-encoding:")){
            const char *v=p+18;
            while(*v&&v<e){if(StartsCase(v,"chunked"))out.chunked=true;v++;}
        }
        p=e+1;
    }
    return true;
}
static bool DecodeChunked(const u8 *in,unsigned size,u8 *out,unsigned &outlen)
{
    unsigned ip=0,op=0;
    while(ip<size){
        unsigned chunk=0,digits=0;
        while(ip<size){
            u8 c=in[ip];
            if(c==';'||c=='\r'||c=='\n')break;
            unsigned digit=0;
            if(c>='0'&&c<='9')digit=c-'0';
            else if(c>='a'&&c<='f')digit=c-'a'+10;
            else if(c>='A'&&c<='F')digit=c-'A'+10;
            else return false;
            if(chunk>MAX_BODY/16)return false;
            chunk=chunk*16+digit;ip++;digits++;
        }
        if(!digits)return false;
        while(ip<size&&in[ip]!='\n')ip++;
        if(ip>=size)return false;
        ip++;
        if(!chunk){outlen=op;return true;}
        if(chunk>MAX_BODY-op || chunk>size-ip)return false;
        memcpy(out+op,in+ip,chunk);op+=chunk;ip+=chunk;
        if(ip<size&&in[ip]=='\r')ip++;
        if(ip>=size||in[ip]!='\n')return false;
        ip++;
    }
    return false;
}
static unsigned Elapsed(unsigned start){return CTimer::Get()->GetTicks()-start;}
}

static unsigned ExtractBrowserText(char *html,unsigned length)
{
    // Minimal bounded HTML-to-text, not a full browser layout engine.
    // Convert tags to spaces or newlines. Drop <script>/<style> blocks.
    unsigned out=0;
    bool tag=false,space=false,skip=false;
    char tagbuf[32];unsigned tn=0;
    for(unsigned i=0;i<length && html[i] && out<Desktop::BrowserTextCapacity()-2;++i) {
        char c=html[i];
        if(c=='<') {tag=true;tn=0;continue;}
        if(tag) {
            if(c=='>') {
                tag=false;tagbuf[tn]=0;
                // primitive script/style exclusion, case insensitive for common tags
                if(!strncmp(tagbuf,"script",6)||!strncmp(tagbuf,"SCRIPT",6)||
                   !strncmp(tagbuf,"style",5)||!strncmp(tagbuf,"STYLE",5))skip=true;
                if(!strncmp(tagbuf,"/script",7)||!strncmp(tagbuf,"/SCRIPT",7)||
                   !strncmp(tagbuf,"/style",6)||!strncmp(tagbuf,"/STYLE",6))skip=false;
                if(!skip && (tagbuf[0]=='/'||tagbuf[0]=='b'||tagbuf[0]=='B'||
                              tagbuf[0]=='h'||tagbuf[0]=='H'||tagbuf[0]=='p'||tagbuf[0]=='P'||
                              tagbuf[0]=='l'||tagbuf[0]=='L')) {
                    if(out && html[out-1]!='\n')html[out++]='\n';
                }
            } else if(tn<sizeof(tagbuf)-1)tagbuf[tn++]=c;
            continue;
        }
        if(skip)continue;
        if(c=='&') {
            if(i+4<length && !strncmp(html+i,"&amp;",5)) {c='&';i+=4;}
            else if(i+3<length && !strncmp(html+i,"&lt;",4)) {c='<';i+=3;}
            else if(i+3<length && !strncmp(html+i,"&gt;",4)) {c='>';i+=3;}
            else if(i+5<length && !strncmp(html+i,"&quot;",6)) {c='"';i+=5;}
            else if(i+5<length && !strncmp(html+i,"&nbsp;",6)) {c=' ';i+=5;}
        }
        if(c=='\r'||c=='\n'||c=='\t'||c==' ') {
            if(!space && out){html[out++]=' ';space=true;}
        } else if((unsigned char)c>=32) {
            html[out++]=c;space=false;
        }
    }
    html[out]=0;
    return out;
}

struct AliveContext {Desktop *desktop;unsigned requestID;};
static int StillWanted(void *ctx)
{
    auto *a=static_cast<AliveContext *>(ctx);
    return a->desktop->BrowserRequestActive(a->requestID);
}

// One request. Returns false on error (already reported). On a redirect fills `next`.
static bool FetchOnce(CNetSubSystem *net_,Desktop *desktop_,const char *url,unsigned requestID,
                      char *next,unsigned nextSize,unsigned started)
{
    next[0]=0;
    if(!desktop_->BrowserRequestActive(requestID))return false;
    if(!net_->IsRunning()){
        desktop_->BrowserError("NO NETWORK: Wait for Wi-Fi/Ethernet DHCP.");return false;
    }
    char host[160],path[256];
    unsigned port=80;bool tlsWanted=false;
    if(!ParseURL(url,host,sizeof host,path,sizeof path,port,tlsWanted)){
        desktop_->BrowserError("Invalid URL: use http://host/path or https://host/path.");return false;
    }
    desktop_->BrowserStatus("DNS resolving...");
    CIPAddress ip;
    CDNSClient dns(net_);
    bool resolved=dns.Resolve(host,&ip); // Circle DNS internally retries; this call is blocking.
    if(!desktop_->BrowserRequestActive(requestID))return false;
    if(Elapsed(started)>=TOTAL_TIMEOUT_SEC*HZ){
        desktop_->BrowserError("TOTAL TIMEOUT after DNS (>20s)");return false;
    }
    if(!resolved){desktop_->BrowserError("DNS resolution failed or timed out.");return false;}

    desktop_->BrowserStatus("TCP connecting (max 5s)...");
    CSocket sock(net_,IPPROTO_TCP);
    // The companion build script patches Circle CTCPConnection::Connect()
    // to use WaitWithTimeout(5*1000000). A socket timeout setting alone
    // does NOT bound Circle's original synchronous Connect() call.
    if(sock.Connect(ip,(u16)port)<0){
        if(desktop_->BrowserRequestActive(requestID))desktop_->BrowserError("TCP connect failed / 5s timeout.");
        return false;
    }
    if(!desktop_->BrowserRequestActive(requestID))return false;
    if(Elapsed(started)>=TOTAL_TIMEOUT_SEC*HZ){
        desktop_->BrowserError("TOTAL TIMEOUT after TCP connect.");return false;
    }
    sock.SetOptionSendTimeout(3*1000000);
    // 0125: TLS on top of the TCP socket for https://. / https 走 TLS。
    XdosTls *tls=nullptr;
    struct TlsCloser {XdosTls *&t;~TlsCloser(){if(t)xdos_tls_close(t);}} closer{tls};
    char tlsInfo[128]="";
    if(tlsWanted){
        desktop_->BrowserStatus("TLS handshake...");
        AliveContext alive{desktop_,requestID};
        char reason[128];
        tls=xdos_tls_open(&sock,host,15000,StillWanted,&alive,reason,sizeof reason);
        if(!tls){
            if(desktop_->BrowserRequestActive(requestID))desktop_->BrowserError(reason);
            return false;
        }
        strncpy(tlsInfo,xdos_tls_info(tls),sizeof tlsInfo-1);
    }
    auto Send=[&](const void *data,unsigned size)->int{
        return tls ? xdos_tls_send(tls,data,size) : sock.Send(data,size,0);
    };
    auto Receive=[&](void *data,unsigned size)->int{
        return tls ? xdos_tls_recv(tls,data,size) : sock.Receive(data,size,MSG_DONTWAIT);
    };
    // HTTP/1.0 + identity simplifies a resource-limited bare-metal browser.
    CString request;
    request.Format("GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: XDOS-ARM32/0.6\r\n"
                   "Accept-Encoding: identity\r\nConnection: close\r\n\r\n",path,host);
    const char *text=(const char *)request;unsigned left=request.GetLength();
    while(left){
        if(!desktop_->BrowserRequestActive(requestID))return false;
        if(Elapsed(started)>=TOTAL_TIMEOUT_SEC*HZ){desktop_->BrowserError("TOTAL TIMEOUT during HTTP send.");return false;}
        int sent=Send(text,left);
        if(sent<=0){
            if(desktop_->BrowserRequestActive(requestID))
                desktop_->BrowserError("HTTP send failed / timeout.");
            return false;
        }
        text+=sent;left-=(unsigned)sent;
    }
    desktop_->BrowserStatus(tls ? tlsInfo : "HTTP receiving...");
    unsigned received=0,lastData=CTimer::Get()->GetTicks();
    unsigned shownSec=0;
    HeaderInfo info={0,false,false,0};int headerEnd=-1;
    bool ended=false;
    while(true){
        if(!desktop_->BrowserRequestActive(requestID))return false;
        if(Elapsed(started)>=TOTAL_TIMEOUT_SEC*HZ){desktop_->BrowserError("TOTAL TIMEOUT (30 seconds).");return false;}
        if(Elapsed(lastData)>=READ_IDLE_TIMEOUT_SEC*HZ){
            desktop_->BrowserError("RECEIVE TIMEOUT (8 seconds without data).");return false;
        }
        u8 buf[FRAME_BUFFER_SIZE];
        int n=Receive(buf,sizeof buf);
        if(n>0){
            if(received+(unsigned)n>MAX_RAW){desktop_->BrowserError("HTTP response too large (56 KiB).");return false;}
            memcpy(raw+received,buf,(unsigned)n);received+=(unsigned)n;
            lastData=CTimer::Get()->GetTicks();
            if(headerEnd<0){
                headerEnd=HeaderEnd(raw,received);
                if(headerEnd<0 && received>=HEADER_MAX){
                    desktop_->BrowserError("HTTP header too large.");return false;
                }
                if(headerEnd>=0){
                    if(!ParseHeader(raw,(unsigned)headerEnd,info)){
                        desktop_->BrowserError("Invalid HTTP response headers.");return false;
                    }
                    if(info.code>=300 && info.code<400 && info.location[0]){
                        // Redirect: absolute, or relative to this host. / 轉址。
                        if(!strncmp(info.location,"http://",7)||!strncmp(info.location,"https://",8))
                            strncpy(next,info.location,nextSize-1);
                        else{
                            CString base;
                            if((tlsWanted&&port==443)||(!tlsWanted&&port==80))
                                base.Format("%s://%s",tlsWanted?"https":"http",host);
                            else base.Format("%s://%s:%u",tlsWanted?"https":"http",host,port);
                            CString full;
                            full.Format("%s%s%s",(const char *)base,info.location[0]=='/'?"":"/",info.location);
                            strncpy(next,(const char *)full,nextSize-1);
                        }
                        next[nextSize-1]=0;
                        return true;
                    }
                    if(info.code!=200){
                        CString why;
                        why.Format("HTTP status %d.",info.code);
                        desktop_->BrowserError((const char *)why);return false;
                    }
                    if(info.hasLength && info.length>MAX_BODY){
                        desktop_->BrowserError("HTTP body exceeds 48 KiB.");return false;
                    }
                }
            }
            if(headerEnd>=0 && !info.chunked && info.hasLength &&
               received-(unsigned)headerEnd>=info.length){ended=true;break;}
        }else if(n<0){
            // Circle may report a connection reset after the peer closes.
            // Accept only when valid headers have already been received.
            if(headerEnd>=0){ended=true;break;}
            desktop_->BrowserError("HTTP connection closed before headers.");return false;
        }else{
            unsigned sec=Elapsed(started)/HZ;
            if(sec!=shownSec){
                shownSec=sec;
                CString progress;
                progress.Format("Receiving %u bytes / %u of 30 seconds",received,sec);
                desktop_->BrowserStatus((const char*)progress);
            }
            CScheduler::Get()->MsSleep(10);
        }
    }
    if(!ended||headerEnd<0){desktop_->BrowserError("Incomplete HTTP response.");return false;}
    unsigned available=received-(unsigned)headerEnd;
    unsigned count=0;
    if(info.chunked){
        if(!DecodeChunked(raw+headerEnd,available,body,count)){
            desktop_->BrowserError("Incomplete/invalid chunked HTTP body.");return false;
        }
    }else{
        count=info.hasLength?info.length:available;
        if(count>available){desktop_->BrowserError("HTTP response truncated.");return false;}
        if(count>MAX_BODY){desktop_->BrowserError("HTTP body exceeds 48 KiB.");return false;}
        memcpy(body,raw+headerEnd,count);
    }
    body[count]=0;
    if(!desktop_->BrowserRequestActive(requestID))return false;
    auto *page = reinterpret_cast<char *>(body);
    desktop_->BrowserLoaded(page,ExtractBrowserText(page,count));
    if(tls)desktop_->BrowserStatus(tlsInfo);
    return true;
}

static bool Fetch(CNetSubSystem *net_,Desktop *desktop_,const char *url,unsigned requestID)
{
    const unsigned started=CTimer::Get()->GetTicks();
    static char current[256],next[256];
    strncpy(current,url,sizeof current-1);current[sizeof current-1]=0;
    for(unsigned hop=0;hop<=MAX_REDIRECTS;++hop){
        if(!FetchOnce(net_,desktop_,current,requestID,next,sizeof next,started))return false;
        if(!next[0])return true;
        if(!desktop_->BrowserRequestActive(requestID))return false;
        CString status;
        status.Format("Redirect to %s",next);
        desktop_->BrowserStatus((const char *)status);
        strcpy(current,next);
    }
    desktop_->BrowserError("Too many redirects.");
    return false;
}

extern "C" void xdos_browser_fetch(void *network,void *desktop,const char *url,unsigned requestID)
{
    Fetch(static_cast<CNetSubSystem *>(network),static_cast<Desktop *>(desktop),url,requestID);
}

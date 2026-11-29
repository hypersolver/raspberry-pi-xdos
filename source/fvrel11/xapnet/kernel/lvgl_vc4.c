#define XDOS_VC4_SCROLL_SYNC 1
#define XDOS_VC4_TUNE 1
#include "lvgl_vc4.h"
#ifndef XDOS_VC4_TUNE
#define XDOS_VC4_TUNE 0
#endif
#ifndef XDOS_VC4_SCROLL_SYNC
#define XDOS_VC4_SCROLL_SYNC 0
#endif
#include "bcm_host.h"
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

static EGLConfig config;
static EGLDisplay display = EGL_NO_DISPLAY;
static EGLSurface surface = EGL_NO_SURFACE;
static EGLContext context = EGL_NO_CONTEXT;
static DISPMANX_DISPLAY_HANDLE_T monitor;
static EGL_DISPMANX_WINDOW_T window;
static GLuint texture;
static GLuint spare_texture,scroll_fbo,scroll_program,present_program;
static GLint scroll_delta,scroll_left,scroll_right,scroll_top,scroll_bottom,scroll_height;
static unsigned surface_width,surface_height;   /* LVGL / texture size (logical) */
static unsigned present_width,present_height;   /* EGL window size (physical) */
/* 0068 (user 2026-11-24 "KIOSK 直立模式"): screen rotation done by the GPU when the
   frame is presented. LVGL draws a portrait (logical) texture; the present pass samples
   it with rotated coordinates into the landscape window, so no HVS transposer is used
   (firmware display_hdmi_rotate made every frame 60-80 ms slower). */
static unsigned rotation;
void xdos_vc4_set_rotation(unsigned degrees) { rotation=degrees%360; }
static unsigned output_width,output_height;
static int scroll_supported;
static int active;
#if XDOS_VC4_TUNE
// Defined in addon/linux/completion.cpp. While set, VCHIQ waits Yield
// instead of sleeping, so a GPU reply is consumed without waiting for the
// next 100 Hz timer tick after WFI.
extern volatile int xdos_vc4_busy;
#define VC4_BUSY_BEGIN() (xdos_vc4_busy=1)
#define VC4_BUSY_END() (xdos_vc4_busy=0)
#else
#define VC4_BUSY_BEGIN() ((void)0)
#define VC4_BUSY_END() ((void)0)
#endif

#if XDOS_VC4_UPLOAD_DIFF
typedef struct { unsigned left,right; } KnownRow;
static KnownRow *known_rows;
static uint16_t *texture_shadow,*upload_scratch;
static size_t scratch_bytes;
static int diff_frame;
#endif

void xdos_vc4_track_uploads(int enabled)
{
#if XDOS_VC4_UPLOAD_DIFF
    diff_frame=0;
    if (!enabled) {
        free(known_rows);
        free(texture_shadow);
        free(upload_scratch);
        known_rows=NULL;
        texture_shadow=upload_scratch=NULL;
        scratch_bytes=0;
    } else if (active && !known_rows) {
        texture_shadow=malloc((size_t)surface_width*surface_height*sizeof *texture_shadow);
        known_rows=calloc(surface_height,sizeof *known_rows);
        if (!texture_shadow || !known_rows) xdos_vc4_track_uploads(0);
    }
#else
    (void)enabled;
#endif
}

void xdos_vc4_diff_frame(void)
{
#if XDOS_VC4_UPLOAD_DIFF
    diff_frame=known_rows!=NULL;
#endif
}

#if XDOS_VC4_UPLOAD_DIFF
static int same_pixels(const uint16_t *a,const uint16_t *b,unsigned count)
{
#if defined(__ARM_NEON)
    while (count>=32) {
        uint16x8_t bits=vorrq_u16(veorq_u16(vld1q_u16(a),vld1q_u16(b)),
                                  veorq_u16(vld1q_u16(a+8),vld1q_u16(b+8)));
        bits=vorrq_u16(bits,veorq_u16(vld1q_u16(a+16),vld1q_u16(b+16)));
        bits=vorrq_u16(bits,veorq_u16(vld1q_u16(a+24),vld1q_u16(b+24)));
        const uint64x2_t words=vreinterpretq_u64_u16(bits);
        if (vgetq_lane_u64(words,0) | vgetq_lane_u64(words,1)) return 0;
        a+=32;
        b+=32;
        count-=32;
    }
#endif
    return !memcmp(a,b,(size_t)count*sizeof *a);
}

static unsigned upload_changed(unsigned x,unsigned y,unsigned width,unsigned height,
                               const uint16_t *pixels)
{
    unsigned left=0,top=0,right=width,bottom=height;
    if (diff_frame) {
        left=width;
        top=height;
        right=bottom=0;
        for (unsigned row=0;row<height;++row) {
            const KnownRow known=known_rows[y+row];
            const uint16_t *src=pixels+(size_t)row*width;
            const uint16_t *old=texture_shadow+(size_t)(y+row)*surface_width+x;
            unsigned first=0,last=width;
            if (x>=known.left && x+width<=known.right) {
                if (same_pixels(src,old,width)) continue;
                while (last-first>32 && same_pixels(src+first,old+first,32)) first+=32;
                while (last-first>32 && same_pixels(src+last-32,old+last-32,32)) last-=32;
            }
            if (first<left) left=first;
            if (last>right) right=last;
            if (row<top) top=row;
            bottom=row+1;
        }
        if (top==height) return 0;
    }

    const uint16_t *upload=pixels+(size_t)top*width;
    if (right-left!=width) {
        const size_t bytes=(size_t)(right-left)*(bottom-top)*sizeof *pixels;
        if (bytes>scratch_bytes) {
            void *buffer=realloc(upload_scratch,bytes);
            if (buffer) {
                upload_scratch=buffer;
                scratch_bytes=bytes;
            }
        }
        if (bytes<=scratch_bytes) {
            for (unsigned row=top;row<bottom;++row)
                memcpy(upload_scratch+(size_t)(row-top)*(right-left),
                       pixels+(size_t)row*width+left,(right-left)*sizeof *pixels);
            upload=upload_scratch;
        } else {
            left=0;
            right=width;
        }
    }
    glTexSubImage2D(GL_TEXTURE_2D,0,x+left,y+top,right-left,bottom-top,
                    GL_RGB,GL_UNSIGNED_SHORT_5_6_5,upload);
    // Unchanged pixels outside this rectangle are already in the shadow.
    for (unsigned row=top;row<bottom;++row) {
        KnownRow *known=&known_rows[y+row];
        memcpy(texture_shadow+(size_t)(y+row)*surface_width+x+left,
               pixels+(size_t)row*width+left,(right-left)*sizeof *pixels);
        if (known->right<=known->left || x>known->right || x+width<known->left) {
            known->left=x;
            known->right=x+width;
        } else {
            if (x<known->left) known->left=x;
            if (x+width>known->right) known->right=x+width;
        }
    }
    return (right-left)*(bottom-top)*sizeof *pixels;
}
#endif

void xdos_vc4_stop(void)
{
    xdos_vc4_track_uploads(0);
    active=0;
    scroll_supported=0;
    if (display!=EGL_NO_DISPLAY) {
        eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
        if (surface!=EGL_NO_SURFACE) eglDestroySurface(display,surface);
        if (context!=EGL_NO_CONTEXT) eglDestroyContext(display,context);
        eglTerminate(display);
    }
    display=EGL_NO_DISPLAY;
    surface=EGL_NO_SURFACE;
    context=EGL_NO_CONTEXT;
    if (window.element) {
        DISPMANX_UPDATE_HANDLE_T update=vc_dispmanx_update_start(0);
        if (update) {
            vc_dispmanx_element_remove(update,window.element);
            vc_dispmanx_update_submit_sync(update);
        }
        window.element=0;
    }
    if (monitor) vc_dispmanx_display_close(monitor);
    monitor=0;
}

static GLuint shader(GLenum type,const char *text)
{
    GLuint id=glCreateShader(type);
    GLint compiled=0;
    glShaderSource(id,1,&text,0);
    glCompileShader(id);
    glGetShaderiv(id,GL_COMPILE_STATUS,&compiled);
    if (!compiled) {
        glDeleteShader(id);
        return 0;
    }
    return id;
}

static GLuint create_program(const char *vertex_text,const char *fragment_text)
{
    const GLuint vertex=shader(GL_VERTEX_SHADER,vertex_text);
    const GLuint fragment=shader(GL_FRAGMENT_SHADER,fragment_text);
    if (!vertex || !fragment) return 0;
    const GLuint program=glCreateProgram();
    glAttachShader(program,vertex);
    glAttachShader(program,fragment);
    glBindAttribLocation(program,0,"pos");
    glLinkProgram(program);
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    GLint linked=0;
    glGetProgramiv(program,GL_LINK_STATUS,&linked);
    if (!linked) {
        glDeleteProgram(program);
        return 0;
    }
    return program;
}

static void init_texture(GLuint *target,unsigned width,unsigned height)
{
    glGenTextures(1,target);
    glBindTexture(GL_TEXTURE_2D,*target);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGB,width,height,0,GL_RGB,GL_UNSIGNED_SHORT_5_6_5,0);
}

static void setup_scroll(unsigned width,unsigned height)
{
    scroll_program=create_program(
        "attribute vec2 pos; varying vec2 uv;"
        "void main(){gl_Position=vec4(pos,0.,1.);uv=(pos+1.)*.5;}",
        "precision highp float; varying vec2 uv; uniform sampler2D pixels;"
        "uniform float dy,left,right,top,bottom,height;"
        "void main(){vec2 at=uv;float y=gl_FragCoord.y;"
        "if(gl_FragCoord.x>=left && gl_FragCoord.x<right && y>=top && y<bottom && y+dy>=top && y+dy<bottom)"
        "at.y+=dy/height;gl_FragColor=texture2D(pixels,at);}");
    if (!scroll_program) return;
    glUseProgram(scroll_program);
    glUniform1i(glGetUniformLocation(scroll_program,"pixels"),0);
    scroll_delta=glGetUniformLocation(scroll_program,"dy");
    scroll_left=glGetUniformLocation(scroll_program,"left");
    scroll_right=glGetUniformLocation(scroll_program,"right");
    scroll_top=glGetUniformLocation(scroll_program,"top");
    scroll_bottom=glGetUniformLocation(scroll_program,"bottom");
    scroll_height=glGetUniformLocation(scroll_program,"height");
    glUniform1f(scroll_height,height);
    init_texture(&spare_texture,width,height);
    glGenFramebuffers(1,&scroll_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER,scroll_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,spare_texture,0);
    scroll_supported=glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER,0);
    glUseProgram(present_program);
    glBindTexture(GL_TEXTURE_2D,texture);
    if (glGetError()!=GL_NO_ERROR) scroll_supported=0;
}

static int setup(unsigned width,unsigned height)
{
#if XDOS_VC4_TUNE
    // RGB565 back buffer halves fill and HVS scanout bandwidth versus RGBA8888.
    static const EGLint config_attributes[]={
        EGL_RED_SIZE,5,EGL_GREEN_SIZE,6,EGL_BLUE_SIZE,5,
        EGL_SURFACE_TYPE,EGL_WINDOW_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES2_BIT,EGL_NONE
    };
#else
    static const EGLint config_attributes[]={
        EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,
        EGL_SURFACE_TYPE,EGL_WINDOW_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES2_BIT,EGL_NONE
    };
#endif
    static const EGLint context_attributes[]={EGL_CONTEXT_CLIENT_VERSION,2,EGL_NONE};
    EGLint count;
    display=eglGetDisplay(EGL_DEFAULT_DISPLAY);
#if XDOS_VC4_TUNE
    // eglChooseConfig sorts deeper colour first, so pick exact 5/6/5 ourselves.
    EGLConfig configs[32];
    if (display==EGL_NO_DISPLAY || !eglInitialize(display,0,0) ||
        !eglChooseConfig(display,config_attributes,configs,32,&count) || count<1 ||
        !eglBindAPI(EGL_OPENGL_ES_API)) return 0;
    config=configs[0];
    for (EGLint i=0;i<count;++i) {
        EGLint r=0,g=0,b=0,a=0;
        eglGetConfigAttrib(display,configs[i],EGL_RED_SIZE,&r);
        eglGetConfigAttrib(display,configs[i],EGL_GREEN_SIZE,&g);
        eglGetConfigAttrib(display,configs[i],EGL_BLUE_SIZE,&b);
        eglGetConfigAttrib(display,configs[i],EGL_ALPHA_SIZE,&a);
        if (r==5 && g==6 && b==5 && a==0) {
            config=configs[i];
            break;
        }
    }
#else
    if (display==EGL_NO_DISPLAY || !eglInitialize(display,0,0) ||
        !eglChooseConfig(display,config_attributes,&config,1,&count) || count<1 ||
        !eglBindAPI(EGL_OPENGL_ES_API)) return 0;
#endif
    context=eglCreateContext(display,config,EGL_NO_CONTEXT,context_attributes);
    if (context==EGL_NO_CONTEXT) return 0;

    uint32_t physical_width,physical_height;
    if (graphics_get_display_size(0,&physical_width,&physical_height)<0) return 0;
    output_width=physical_width;
    output_height=physical_height;
    monitor=vc_dispmanx_display_open(0);
    if (!monitor) return 0;
    DISPMANX_UPDATE_HANDLE_T update=vc_dispmanx_update_start(0);
    if (!update) return 0;
    const int sideways=rotation==90 || rotation==270;
    const unsigned window_width=sideways ? height : width, window_height=sideways ? width : height;
    VC_RECT_T destination={0,0,physical_width,physical_height};
    VC_RECT_T source={0,0,window_width<<16,window_height<<16};
#if XDOS_VC4_TUNE
    // The desktop layer is opaque: skip per-pixel alpha blending in the HVS.
    VC_DISPMANX_ALPHA_T opaque={DISPMANX_FLAGS_ALPHA_FIXED_ALL_PIXELS,255,0};
    window.element=vc_dispmanx_element_add(update,monitor,2,&destination,0,&source,
                                           DISPMANX_PROTECTION_NONE,&opaque,0,0);
#else
    window.element=vc_dispmanx_element_add(update,monitor,2,&destination,0,&source,
                                           DISPMANX_PROTECTION_NONE,0,0,0);
#endif
    window.width=window_width;
    window.height=window_height;
    if (vc_dispmanx_update_submit_sync(update)!=0 || !window.element) return 0;
    surface=eglCreateWindowSurface(display,config,&window,0);
    if (surface==EGL_NO_SURFACE || !eglMakeCurrent(display,surface,surface,context) ||
        !eglSwapInterval(display,1)) return 0;

    /* p = window position (0..1, y down); uv = texture position. 90: content turned
       clockwise (lu = pv, lv = 1 - pu); 270: lu = 1 - pv, lv = pu; 180: both flipped. */
    present_program=create_program(
        rotation==90 ?
        "attribute vec2 pos; varying vec2 uv;"
        "void main(){gl_Position=vec4(pos,0.,1.);vec2 p=(pos+1.)*.5;p.y=1.-p.y;uv=vec2(p.y,1.-p.x);}" :
        rotation==270 ?
        "attribute vec2 pos; varying vec2 uv;"
        "void main(){gl_Position=vec4(pos,0.,1.);vec2 p=(pos+1.)*.5;p.y=1.-p.y;uv=vec2(1.-p.y,p.x);}" :
        rotation==180 ?
        "attribute vec2 pos; varying vec2 uv;"
        "void main(){gl_Position=vec4(pos,0.,1.);vec2 p=(pos+1.)*.5;p.y=1.-p.y;uv=vec2(1.-p.x,1.-p.y);}" :
        "attribute vec2 pos; varying vec2 uv;"
        "void main(){gl_Position=vec4(pos,0.,1.);uv=(pos+1.)*.5;uv.y=1.-uv.y;}",
        "precision mediump float; varying vec2 uv; uniform sampler2D pixels;"
        "void main(){gl_FragColor=texture2D(pixels,uv);}");
    if (!present_program) return 0;
    glUseProgram(present_program);
    glUniform1i(glGetUniformLocation(present_program,"pixels"),0);
    static const GLfloat corners[]={-1,-1,1,-1,-1,1,1,1};
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,0,corners);
    glViewport(0,0,window_width,window_height);

    glPixelStorei(GL_UNPACK_ALIGNMENT,2);
    init_texture(&texture,width,height);
    if (glGetError()!=GL_NO_ERROR) return 0;
    surface_width=width;
    surface_height=height;
    present_width=window_width;
    present_height=window_height;
    if (!rotation) setup_scroll(width,height);   /* GPU scroll cache works in window space */
    else scroll_supported=0;
    return 1;
}

int xdos_vc4_start(unsigned width,unsigned height)
{
    bcm_host_init();
    active=setup(width,height);
    if (!active) xdos_vc4_stop();
    return active;
}

int xdos_vc4_active(void)
{
    return active;
}

void xdos_vc4_get_geometry(unsigned *width,unsigned *height,
                           unsigned *hdmi_width,unsigned *hdmi_height)
{
    *width=active ? surface_width : 0;
    *height=active ? surface_height : 0;
    *hdmi_width=active ? output_width : 0;
    *hdmi_height=active ? output_height : 0;
}

int xdos_vc4_shift_scroll(int delta,unsigned right,unsigned top)
{
    return xdos_vc4_shift_viewport(delta,0,top,right,surface_height);
}

int xdos_vc4_shift_viewport(int delta,unsigned left,unsigned top,unsigned right,unsigned bottom)
{
    if (!active || !scroll_supported || !delta || left>=right || top>=bottom ||
        right>surface_width || bottom>surface_height) return 0;
    VC4_BUSY_BEGIN();
    glBindFramebuffer(GL_FRAMEBUFFER,scroll_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,spare_texture,0);
    glUseProgram(scroll_program);
    glUniform1f(scroll_delta,delta);
    glUniform1f(scroll_left,left);
    glUniform1f(scroll_right,right);
    glUniform1f(scroll_top,top);
    glUniform1f(scroll_bottom,bottom);
    glDrawArrays(GL_TRIANGLE_STRIP,0,4);
#if XDOS_VC4_SCROLL_SYNC
    // The shift render writes every row of the spare texture, including the
    // stale band LVGL is about to repaint. Without a fence the following
    // glTexSubImage2D can land first and be overwritten by the still-running
    // shift, leaving old pixels at the newly exposed edge (seen at 1080p,
    // where the full-surface pass takes longest).
    glFinish();
#endif
    glBindFramebuffer(GL_FRAMEBUFFER,0);
    glUseProgram(present_program);
    // glGetError is a synchronous VCHIQ round trip; kept here because a
    // failed shift must fall back before textures are swapped.
    if (glGetError()!=GL_NO_ERROR) {
        VC4_BUSY_END();
        scroll_supported=0;
        return 0;
    }
    VC4_BUSY_END();
    const GLuint old=texture;
    texture=spare_texture;
    spare_texture=old;
    glBindTexture(GL_TEXTURE_2D,texture);
#if XDOS_VC4_UPLOAD_DIFF
    if (known_rows) memset(known_rows+top,0,(bottom-top)*sizeof *known_rows);
#endif
    return 1;
}

int xdos_vc4_upload(unsigned x,unsigned y,unsigned width,unsigned height,
                    const void *rgb565,int last,XdosVc4Timing *timing)
{
    if (!active) return 0;
    VC4_BUSY_BEGIN();
    const unsigned start=xdos_vc4_clock_us();
#if XDOS_VC4_UPLOAD_DIFF
    if (known_rows) timing->uploaded_bytes=upload_changed(x,y,width,height,rgb565);
    else
#endif
    {
        glTexSubImage2D(GL_TEXTURE_2D,0,x,y,width,height,GL_RGB,GL_UNSIGNED_SHORT_5_6_5,rgb565);
        timing->uploaded_bytes=width*height*2;
    }
    const unsigned uploaded=xdos_vc4_clock_us();
    timing->upload_us=uploaded-start;
    timing->draw_us=timing->finish_us=timing->swap_us=0;
    if (last) {
#if XDOS_VC4_UPLOAD_DIFF
        diff_frame=0;
#endif
        glDrawArrays(GL_TRIANGLE_STRIP,0,4);
        const unsigned submitted=xdos_vc4_clock_us();
#if !XDOS_VC4_TUNE
        // eglSwapBuffers already synchronises; the tuned build skips this stall.
        glFinish();
#endif
        const unsigned drawn=xdos_vc4_clock_us();
        if (!eglSwapBuffers(display,surface)) {
            VC4_BUSY_END();
            return -1;
        }
        timing->draw_us=submitted-uploaded;
        timing->finish_us=drawn-submitted;
        timing->swap_us=xdos_vc4_clock_us()-drawn;
    }
#if XDOS_VC4_TUNE
    // Check errors once per frame: each glGetError is a synchronous round trip.
    // A failure in any chunk is still reported before the frame is accepted.
    if (!last) {
        VC4_BUSY_END();
        return 1;
    }
#endif
    const int result=glGetError()==GL_NO_ERROR ? 1 : -1;
    VC4_BUSY_END();
    return result;
}
#include "video_transport.h"
static unsigned VideoWidth, VideoHeight, VideoBufferHeight, VideoFrameBytes;
static GLuint video_shader(GLenum type,const char *source)
{
    GLuint shader=glCreateShader(type);
    glShaderSource(shader,1,&source,NULL);
    glCompileShader(shader);
    GLint ok=0;
    glGetShaderiv(shader,GL_COMPILE_STATUS,&ok);
    if (!ok) {
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

static bool video_graphics(GLuint textures[3])
{
    GLuint v=video_shader(GL_VERTEX_SHADER,
        "attribute vec2 pos; varying vec2 uv;"
        "void main(){gl_Position=vec4(pos,0.,1.);uv=vec2(pos.x+1.,1.-pos.y)*.5;}");
    GLuint f=video_shader(GL_FRAGMENT_SHADER,
        "precision mediump float; varying vec2 uv; uniform sampler2D yy,uu,vv;"
        "void main(){float y=1.164*(texture2D(yy,uv).r-.0625);"
        "float u=texture2D(uu,uv).r-.5;float v=texture2D(vv,uv).r-.5;"
        "gl_FragColor=vec4(y+1.596*v,y-.392*u-.813*v,y+2.017*u,1.);}");
    if (!v || !f) return false;
    GLuint program=glCreateProgram();
    glAttachShader(program,v);
    glAttachShader(program,f);
    glBindAttribLocation(program,0,"pos");
    glLinkProgram(program);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok=0;
    glGetProgramiv(program,GL_LINK_STATUS,&ok);
    if (!ok) return false;
    glUseProgram(program);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glGenTextures(3,textures);
    const char *names[]={"yy","uu","vv"};
    for (unsigned plane=0;plane<3;++plane) {
        const unsigned shift=plane!=0;
        glUniform1i(glGetUniformLocation(program,names[plane]),plane);
        glActiveTexture(GL_TEXTURE0+plane);
        glBindTexture(GL_TEXTURE_2D,textures[plane]);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D,0,GL_LUMINANCE,VideoWidth>>shift,VideoHeight>>shift,0,
                     GL_LUMINANCE,GL_UNSIGNED_BYTE,NULL);
    }
    static const GLfloat positions[]={-1,-1,1,-1,-1,1,1,1};
    glBindBuffer(GL_ARRAY_BUFFER,0);
    glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,0,positions);
    glEnableVertexAttribArray(0);
    return eglSwapInterval(display,1) && glGetError()==GL_NO_ERROR;
}

static void video_prepare(const GLuint textures[3],uint32_t address)
{
    xdos_video_cache_sync(address,VideoFrameBytes);
    const unsigned luma=VideoWidth*VideoBufferHeight;
    const unsigned sizes[]={luma,luma/4,luma/4};
    const uint8_t *data=(const uint8_t *)(uintptr_t)address;
    for (unsigned plane=0;plane<3;++plane) {
        const unsigned shift=plane!=0;
        glActiveTexture(GL_TEXTURE0+plane);
        glBindTexture(GL_TEXTURE_2D,textures[plane]);
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,VideoWidth>>shift,VideoHeight>>shift,
                        GL_LUMINANCE,GL_UNSIGNED_BYTE,data);
        data+=sizes[plane];
    }
    glDrawArrays(GL_TRIANGLE_STRIP,0,4);
}

static bool video_swap(void)
{
    return eglSwapBuffers(display,surface) && glGetError()==GL_NO_ERROR;
}


#define XDOS_PLAYER_OPTIMIZED 1
#define xdos_vc4_play_mp4 xdos_vc4_play_mp4_gles
#include "mp4_playback.inc"
#undef xdos_vc4_play_mp4

/* 0091: with the LVGL direct page flip the GLES presenter is not started at boot. Start
 * it for the length of one video (the EGL window covers the framebuffer) and give the
 * screen back afterwards; LVGL redraws the whole screen once. */
extern volatile int xdos_lv_direct_active __attribute__((weak));
extern volatile int xdos_lv_direct_redraw __attribute__((weak));
static unsigned direct_width,direct_height;
void xdos_vc4_direct_size(unsigned width,unsigned height)
{
    direct_width=width;
    direct_height=height;
}
int xdos_vc4_play_mp4(int (*read_at)(int64_t,void *,size_t,void *),
                      void *file, int64_t size, int (*cancelled)(void))
{
    int started=0;
    if (!active && direct_width) {   /* direct mode at boot (also after a 0103 fallback) */
        started=xdos_vc4_start(direct_width,direct_height);
        if (!started) { xdos_video_log("[PLAY] GLES presenter could not start"); return -1; }
    }
    const int result=xdos_vc4_play_mp4_gles(read_at,file,size,cancelled);
    if (started) {
        xdos_vc4_stop();
        if (&xdos_lv_direct_redraw) xdos_lv_direct_redraw=1;
    }
    return result;
}

/* Reuse the host connection opened by the VC4 presenter. */
int xdos_vc4_power_off_hdmi(void)
{
    VCHI_INSTANCE_T instance = 0;
    VCHI_CONNECTION_T *connection = 0;
    vc_host_get_vchi_state(&instance, &connection);
    if (!instance || !connection || vc_vchi_tv_init(instance, &connection, 1) != 0)
        return 0;
    return vc_tv_power_off() == 0;
}

/* 0173 (user 2026-11-28 "方式 A：硬體縮放"): full-screen overlay for apps that draw at their own
 * resolution (Doom 320x200). The picture goes into a DispmanX resource (RGB565) and the HVS
 * scales it to the whole HDMI output in hardware, keeping the aspect ratio (black bars).
 * No HDMI mode change, no flicker, no CPU scaling. Two resources: one shown, one written.
 * Core 0 only. / 全螢幕覆蓋層：XAPP 用自己的解析度畫，HVS 硬體放大到整個螢幕並保持比例。 */
static DISPMANX_DISPLAY_HANDLE_T overlay_display;
static DISPMANX_ELEMENT_HANDLE_T overlay_element;
static DISPMANX_ELEMENT_HANDLE_T overlay_black;
static DISPMANX_RESOURCE_HANDLE_T overlay_res[2], overlay_black_res;
static unsigned overlay_w, overlay_h, overlay_back;
int xdos_overlay_open(unsigned width, unsigned height, int aspect_w, int aspect_h)
{
    if (overlay_element || !width || !height || width > 1920 || height > 1080) return -1;
    bcm_host_init();
    uint32_t sw = 0, sh = 0;
    if (graphics_get_display_size(0, &sw, &sh) < 0 || !sw || !sh) return -2;
    overlay_display = vc_dispmanx_display_open(0);
    if (!overlay_display) return -3;
    uint32_t native;
    for (int i = 0; i < 2; ++i) {
        overlay_res[i] = vc_dispmanx_resource_create(VC_IMAGE_RGB565, width, height, &native);
        if (!overlay_res[i]) return -4;
    }
    overlay_black_res = vc_dispmanx_resource_create(VC_IMAGE_RGB565, 16, 16, &native);
    static uint16_t black[16 * 16];
    VC_RECT_T small = {0, 0, 16, 16};
    if (overlay_black_res) vc_dispmanx_resource_write_data(overlay_black_res, VC_IMAGE_RGB565, 32, black, &small);
    /* aspect: the shape the picture is meant to have (Doom 320x200 was shown at 4:3) */
    if (aspect_w <= 0 || aspect_h <= 0) { aspect_w = (int)width; aspect_h = (int)height; }
    unsigned dw = sw, dh = (unsigned)((uint64_t)sw * aspect_h / aspect_w);
    if (dh > sh) { dh = sh; dw = (unsigned)((uint64_t)sh * aspect_w / aspect_h); }
    VC_RECT_T dest = {(int32_t)(sw - dw) / 2, (int32_t)(sh - dh) / 2, (int32_t)dw, (int32_t)dh};
    VC_RECT_T src = {0, 0, (int32_t)(width << 16), (int32_t)(height << 16)};
    VC_RECT_T full = {0, 0, (int32_t)sw, (int32_t)sh};
    VC_RECT_T blacksrc = {0, 0, 16 << 16, 16 << 16};
    VC_DISPMANX_ALPHA_T opaque = {DISPMANX_FLAGS_ALPHA_FIXED_ALL_PIXELS, 255, 0};
    DISPMANX_UPDATE_HANDLE_T update = vc_dispmanx_update_start(0);
    if (!update) return -5;
    if (overlay_black_res)   /* the bars: a black layer over the desktop */
        overlay_black = vc_dispmanx_element_add(update, overlay_display, 200, &full, overlay_black_res, &blacksrc,
                                                DISPMANX_PROTECTION_NONE, &opaque, 0, 0);
    overlay_element = vc_dispmanx_element_add(update, overlay_display, 201, &dest, overlay_res[0], &src,
                                              DISPMANX_PROTECTION_NONE, &opaque, 0, 0);
    if (vc_dispmanx_update_submit_sync(update) != 0 || !overlay_element) return -6;
    overlay_w = width; overlay_h = height; overlay_back = 1;
    return 0;
}
int xdos_overlay_frame(const void *rgb565, unsigned pitch_bytes)
{
    if (!overlay_element || !rgb565) return -1;
    VC_RECT_T rect = {0, 0, (int32_t)overlay_w, (int32_t)overlay_h};
    if (vc_dispmanx_resource_write_data(overlay_res[overlay_back], VC_IMAGE_RGB565, (int)pitch_bytes,
                                        (void *)rgb565, &rect) != 0) return -2;
    DISPMANX_UPDATE_HANDLE_T update = vc_dispmanx_update_start(0);
    if (!update) return -3;
    vc_dispmanx_element_change_source(update, overlay_element, overlay_res[overlay_back]);
    vc_dispmanx_update_submit_sync(update);
    overlay_back ^= 1;
    return 0;
}
void xdos_overlay_close(void)
{
    if (overlay_display) {
        DISPMANX_UPDATE_HANDLE_T update = vc_dispmanx_update_start(0);
        if (update) {
            if (overlay_element) vc_dispmanx_element_remove(update, overlay_element);
            if (overlay_black) vc_dispmanx_element_remove(update, overlay_black);
            vc_dispmanx_update_submit_sync(update);
        }
    }
    for (int i = 0; i < 2; ++i) if (overlay_res[i]) vc_dispmanx_resource_delete(overlay_res[i]);
    if (overlay_black_res) vc_dispmanx_resource_delete(overlay_black_res);
    if (overlay_display) vc_dispmanx_display_close(overlay_display);
    overlay_display = 0; overlay_element = overlay_black = 0;
    overlay_res[0] = overlay_res[1] = overlay_black_res = 0;
}

#include "gecko_wayland_gpu_device.h"
#include "gecko_wayland_gpu_image_lifecycle.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QThread>
#include <QMap>
#include <QPointer>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <gbm.h>
#include <xf86drm.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <cstring>
#include <limits>
#include <atomic>

namespace dalinira::engine::wayland {
namespace {
std::atomic<bool> nativeDisabled{false},nativeInUse{false};
bool extension(const char *all,const char *name) {
  if(!all)return false;
  const QByteArray word(name);
  return QByteArray(all).split(' ').contains(word);
}
template<class T>T proc(const char *name){return reinterpret_cast<T>(eglGetProcAddress(name));}
struct Current {
  EGLDisplay display=eglGetCurrentDisplay();EGLContext context=eglGetCurrentContext();
  EGLSurface read=eglGetCurrentSurface(EGL_READ),draw=eglGetCurrentSurface(EGL_DRAW);
  EGLenum api=eglQueryAPI();EGLDisplay target;bool ok;
  Current(EGLDisplay d,EGLContext c):target(d),ok(eglBindAPI(EGL_OPENGL_ES_API) && eglMakeCurrent(d,EGL_NO_SURFACE,EGL_NO_SURFACE,c)){}
  ~Current(){eglBindAPI(api);if(ok){if(display!=EGL_NO_DISPLAY)eglMakeCurrent(display,draw,read,context);
    else eglMakeCurrent(target,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);}}
};
struct ApiBinding { EGLenum api=eglQueryAPI();~ApiBinding(){eglBindAPI(api);} };
}
bool retireGpuSourceLease(AcquireFenceStatus status,std::shared_ptr<GpuSourceLease> &lease) {
  if(!lease)return true;
  if(status!=AcquireFenceStatus::Signaled && !lease->revokeProducer())return false;
  lease.reset();return true;
}
struct GeckoWaylandGpuDevice::Impl {
  // Native objects only; fences, leases and byte accounting live in lifecycle.
  struct Image {
    DmaBufLayout output;
    std::optional<OwnedDmaBufDescriptors> source;
    gbm_bo *bo=nullptr;EGLImageKHR native=EGL_NO_IMAGE_KHR;
    GLuint texture=0,fbo=0;
  };
  int fd=-1;gbm_device *gbm=nullptr;EGLDisplay display=EGL_NO_DISPLAY;
  EGLContext context=EGL_NO_CONTEXT;bool initialized=false,attempted=false,lost=false,ownsSlot=false;
  quint64 renderDevice=0;
  QString renderer;
  QMap<quint64,std::shared_ptr<Image>> images;
  quint64 serial=0;
  QVector<DmaBufFormat> formats;
  GpuImageLifecycle lifecycle{
    [](int fence){return inspectAcquireFence(fence);},
    [this](quint64 id){
      auto it=images.find(id);
      if(it==images.end())return true;
      Current current(display,context);
      if(!current.ok)return false;   // retained; never freed without a context
      destroy(**it);images.erase(it);
      return glGetError()==GL_NO_ERROR;
    },
    [](int fence){if(fence>=0)close(fence);}};
  PFNEGLCREATEIMAGEKHRPROC createImage=nullptr;
  PFNEGLDESTROYIMAGEKHRPROC destroyImage=nullptr;
  PFNEGLCREATESYNCKHRPROC createSync=nullptr;
  PFNEGLDESTROYSYNCKHRPROC destroySync=nullptr;
  PFNEGLDUPNATIVEFENCEFDANDROIDPROC fenceFd=nullptr;
  PFNGLEGLIMAGETARGETTEXTURE2DOESPROC imageTarget=nullptr;
  // Requires this device's context to be current.
  void destroy(Image &i) {
    if(i.fbo)glDeleteFramebuffers(1,&i.fbo);
    if(i.texture)glDeleteTextures(1,&i.texture);
    if(i.native!=EGL_NO_IMAGE_KHR && destroyImage)destroyImage(display,i.native);
    for(auto &p:i.output.planes)if(p.fd>=0){close(p.fd);p.fd=-1;}
    if(i.bo)gbm_bo_destroy(i.bo);
    i.bo=nullptr;i.native=EGL_NO_IMAGE_KHR;i.texture=i.fbo=0;
    i.source.reset();
  }
  EGLImageKHR import(const DmaBufLayout &l) {
    const auto &p=l.planes[0];
    const EGLint attrs[]={EGL_WIDTH,l.pixels.width(),EGL_HEIGHT,l.pixels.height(),
      EGL_LINUX_DRM_FOURCC_EXT,EGLint(l.format),EGL_DMA_BUF_PLANE0_FD_EXT,p.fd,
      EGL_DMA_BUF_PLANE0_OFFSET_EXT,EGLint(p.offset),EGL_DMA_BUF_PLANE0_PITCH_EXT,EGLint(p.stride),
      EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,EGLint(p.modifier&0xffffffff),
      EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT,EGLint(p.modifier>>32),EGL_NONE};
    return createImage(display,EGL_NO_CONTEXT,EGL_LINUX_DMA_BUF_EXT,nullptr,attrs);
  }
  bool texture(EGLImageKHR image,GLuint *texture,GLuint *fbo) {
    glGenTextures(1,texture);glBindTexture(GL_TEXTURE_2D,*texture);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    imageTarget(GL_TEXTURE_2D,image);
    glGenFramebuffers(1,fbo);glBindFramebuffer(GL_FRAMEBUFFER,*fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,*texture,0);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE && glGetError()==GL_NO_ERROR;
  }
};
GeckoWaylandGpuDevice::GeckoWaylandGpuDevice(QObject *parent):QObject(parent),d(new Impl){}
GeckoWaylandGpuDevice::~GeckoWaylandGpuDevice(){
  Q_ASSERT(QThread::currentThread()==thread());
  // Retire every image first (lease callbacks see a Busy lifecycle and cannot
  // mutate it). Running copies need producer revocation and a finished GPU.
  const bool retired=d->lifecycle.retireAll([this]{
    Current current(d->display,d->context);
    if(!current.ok)return false;
    glFinish();
    return glGetError()==GL_NO_ERROR;
  }) && d->images.isEmpty();
  if(!retired){
    // Only one native device can own resources. Retaining its entire Impl in
    // this single process-lifetime slot cannot grow through device recreation.
    nativeDisabled.store(true);
    static Impl *quarantine=nullptr;
    Q_ASSERT(!quarantine);
    quarantine=d.release();
    return;
  }
  if(d->context!=EGL_NO_CONTEXT)eglDestroyContext(d->display,d->context);
  if(d->display!=EGL_NO_DISPLAY)eglTerminate(d->display);
  if(d->gbm)gbm_device_destroy(d->gbm);
  if(d->fd>=0)close(d->fd);
  if(d->ownsSlot)nativeInUse.store(false);
}
void GeckoWaylandGpuDevice::invalidate(const char *why){
  const bool wasUsable=d->initialized;
  d->initialized=false;
  if(d->lost || !wasUsable)return;
  d->lost=true;
  QMetaObject::invokeMethod(this,[self=QPointer<GeckoWaylandGpuDevice>(this),reason=QString::fromLatin1(why)]{
    if(self)emit self->contextLost(reason);
  },Qt::QueuedConnection);
}
int GeckoWaylandGpuDevice::openIntelRenderNode(QString *why){
  const QDir sysDrm(QStringLiteral("/sys/class/drm"));
  const QStringList nodes=sysDrm.entryList({QStringLiteral("renderD*")},QDir::Dirs|QDir::System|QDir::NoDotAndDotDot,QDir::Name);
  for(const QString &node:nodes){
    const QString sysNode=sysDrm.filePath(node);
    const QString driverTarget=QFile::symLinkTarget(sysNode+QStringLiteral("/device/driver"));
    // Never open non-i915 nodes (e.g. NVIDIA renderD129): avoids waking or touching discrete GPUs.
    if(QFileInfo(driverTarget).fileName()!=QLatin1String("i915"))continue;
    QFile vendorFile(sysNode+QStringLiteral("/device/vendor"));
    if(vendorFile.open(QIODevice::ReadOnly)){
      const QByteArray vendor=vendorFile.read(32).trimmed().toLower();
      if(!vendor.isEmpty() && vendor!="0x8086")continue;
    }
    const QString devPath=QStringLiteral("/dev/dri/")+node;
    const int fd=::open(QFile::encodeName(devPath).constData(),O_RDWR|O_CLOEXEC|O_NOFOLLOW);
    if(fd<0)continue;
    struct stat st{};
    auto *version=(fstat(fd,&st)==0 && S_ISCHR(st.st_mode) && major(st.st_rdev)==226 && minor(st.st_rdev)>=128)
                      ? drmGetVersion(fd)
                      : nullptr;
    const bool i915=version && version->name && QByteArray(version->name,int(version->name_len))=="i915";
    if(version)drmFreeVersion(version);
    if(i915)return fd;
    ::close(fd);
  }
  if(why)*why=QStringLiteral("no verified Intel i915 DRM render node available");
  return -1;
}
bool GeckoWaylandGpuDevice::initializeIntelRenderNode(QString *why){
  const int fd=openIntelRenderNode(why);
  if(fd<0)return false;
  const bool ok=initializeFromRenderFd(fd,why);
  ::close(fd);
  return ok;
}
bool GeckoWaylandGpuDevice::initializeFromRenderFd(int fd,QString *why){
  const auto fail=[this,why](const char *s){
    if(d->context!=EGL_NO_CONTEXT){eglDestroyContext(d->display,d->context);d->context=EGL_NO_CONTEXT;}
    if(d->display!=EGL_NO_DISPLAY){eglTerminate(d->display);d->display=EGL_NO_DISPLAY;}
    if(d->gbm){gbm_device_destroy(d->gbm);d->gbm=nullptr;}
    if(d->fd>=0){close(d->fd);d->fd=-1;}
    d->renderDevice=0;d->renderer.clear();d->formats.clear();
    if(d->ownsSlot){d->ownsSlot=false;nativeInUse.store(false);}
    if(why)*why=QString::fromLatin1(s);
    return false;
  };
  if(QThread::currentThread()!=thread() || !qApp || thread()!=qApp->thread() || d->attempted)
    return fail("invalid GPU device thread/lifecycle");
  if(nativeDisabled.load() || nativeInUse.load())return fail("native GPU disabled or already in use");
  struct stat st{};
  if(fd<0 || fstat(fd,&st) || !S_ISCHR(st.st_mode) || major(st.st_rdev)!=226 || minor(st.st_rdev)<128)
    return fail("an authorized DRM render-node FD is required");
  auto *version=drmGetVersion(fd);
  const bool i915=version && version->name && QByteArray(version->name,int(version->name_len))=="i915";
  if(version)drmFreeVersion(version);
  if(!i915)return fail("unverified target DRM driver (i915 required)");
  bool available=false;
  if(!nativeInUse.compare_exchange_strong(available,true))return fail("native GPU already in use");
  d->ownsSlot=true;
  d->attempted=true;d->fd=fcntl(fd,F_DUPFD_CLOEXEC,0);
  if(d->fd<0 || !(d->gbm=gbm_create_device(d->fd)))return fail("GBM initialization failed");
  const auto platform=proc<PFNEGLGETPLATFORMDISPLAYEXTPROC>("eglGetPlatformDisplayEXT");
  if(!platform || (d->display=platform(EGL_PLATFORM_GBM_KHR,d->gbm,nullptr))==EGL_NO_DISPLAY ||
     !eglInitialize(d->display,nullptr,nullptr))return fail("native GBM EGL initialization failed");
  const char *ext=eglQueryString(d->display,EGL_EXTENSIONS);
  for(const char *s:{"EGL_EXT_image_dma_buf_import_modifiers","EGL_KHR_surfaceless_context",
                    "EGL_ANDROID_native_fence_sync","EGL_KHR_image_base"})
    if(!extension(ext,s))return fail("required native EGL extension missing");
  d->createImage=proc<PFNEGLCREATEIMAGEKHRPROC>("eglCreateImageKHR");
  d->destroyImage=proc<PFNEGLDESTROYIMAGEKHRPROC>("eglDestroyImageKHR");
  d->createSync=proc<PFNEGLCREATESYNCKHRPROC>("eglCreateSyncKHR");
  d->destroySync=proc<PFNEGLDESTROYSYNCKHRPROC>("eglDestroySyncKHR");
  d->fenceFd=proc<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>("eglDupNativeFenceFDANDROID");
  d->imageTarget=proc<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>("glEGLImageTargetTexture2DOES");
  const auto modifiers=proc<PFNEGLQUERYDMABUFMODIFIERSEXTPROC>("eglQueryDmaBufModifiersEXT");
  if(!d->createImage || !d->destroyImage || !d->createSync || !d->destroySync || !d->fenceFd ||
     !d->imageTarget || !modifiers)return fail("native EGL entry point missing");
  const EGLint configAttrs[]={EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,EGL_NONE};
  EGLConfig config=nullptr;EGLint count=0;
  ApiBinding binding;
  if(!eglBindAPI(EGL_OPENGL_ES_API) || !eglChooseConfig(d->display,configAttrs,&config,1,&count) || count!=1)
    return fail("native GLES3 config unavailable");
  const EGLint contextAttrs[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
  d->context=eglCreateContext(d->display,config,EGL_NO_CONTEXT,contextAttrs);
  if(d->context==EGL_NO_CONTEXT)return fail("native GLES context creation failed");
  Current current(d->display,d->context);
  // Not yet initialized: a failure here is an initialization failure, never
  // a contextLost (that signal is only for a device that was usable).
  if(!current.ok)return fail("native GLES makeCurrent failed");
  const auto *renderer=glGetString(GL_RENDERER);
  const auto *vendor=glGetString(GL_VENDOR);
  const QByteArray name=renderer?QByteArray(reinterpret_cast<const char *>(renderer)).toLower():QByteArray();
  const QByteArray vendorName=vendor?QByteArray(reinterpret_cast<const char *>(vendor)).toLower():QByteArray();
  if(name.isEmpty() || name.contains("llvmpipe") || name.contains("softpipe") || name.contains("software"))
    return fail("software/unknown renderer is not native GPU support");
  if(name.contains("nvidia") || name.contains("nouveau") || vendorName.contains("nvidia") ||
     (!name.contains("intel") && !vendorName.contains("intel")))
    return fail("non-Intel renderer is not permitted on the Intel i915 path");
  for(quint32 format:{DmaBufArgb8888,DmaBufXrgb8888}){
    EGLint n=0;
    if(!modifiers(d->display,EGLint(format),0,nullptr,nullptr,&n) || n<=0 || n>4096)continue;
    QVector<EGLuint64KHR> mods(n);QVector<EGLBoolean> external(n);
    EGLint actual=0;
    if(!modifiers(d->display,EGLint(format),n,mods.data(),external.data(),&actual) || actual<0 || actual>n)
      return fail("invalid native modifier negotiation");
    for(int i=0;i<actual;++i)if(mods[i]==0 && !external[i])d->formats.append({format,0,false});
  }
  if(d->formats.isEmpty())return fail("native linear RGB import unavailable");
  d->renderDevice=quint64(st.st_rdev);
  d->renderer=QString::fromUtf8(reinterpret_cast<const char *>(renderer));
  d->initialized=true;return true;
}
bool GeckoWaylandGpuDevice::isInitialized()const{return d->initialized;}
quint64 GeckoWaylandGpuDevice::renderNodeDevice()const{return d->initialized?d->renderDevice:0;}
QString GeckoWaylandGpuDevice::rendererName()const{return d->initialized?d->renderer:QString();}
QVector<DmaBufFormat> GeckoWaylandGpuDevice::formats()const{return d->formats;}
quint64 GeckoWaylandGpuDevice::allocatedBytes()const{return d->lifecycle.allocatedBytes();}
GeckoWaylandGpuDevice::CopyResult GeckoWaylandGpuDevice::copy(const DmaBufLayout &layout,int acquire,
    std::shared_ptr<GpuSourceLease> sourceLease,QString *why){
  const auto reject=[why](const char *s){if(why)*why=QString::fromLatin1(s);return CopyResult{};};
  if(QThread::currentThread()!=thread() || !d->initialized || !sourceLease)
    return reject("GPU copy device/lease not ready");
  const auto fence=inspectAcquireFence(acquire);
  if(fence==AcquireFenceStatus::Pending)return {CopyStatus::AcquirePending,0};
  if(fence!=AcquireFenceStatus::Signaled)return reject("valid signaled acquire sync-file required");
  auto source=OwnedDmaBufDescriptors::duplicate(layout,d->formats,64ULL*1024*1024,why);
  if(!source)return {};
  // Reserve the entire supported per-image allocation ceiling before GBM.
  constexpr quint64 reservation=64ULL*1024*1024;
  d->lifecycle.drain();
  if(d->lifecycle.size()>=4 || d->lifecycle.allocatedBytes()>256ULL*1024*1024-reservation)
    return reject("GPU copy allocation budget exhausted");
  if(d->serial==std::numeric_limits<quint64>::max())return reject("GPU image counter exhausted");
  Current current(d->display,d->context);
  if(!current.ok){invalidate("GPU context unavailable");return reject("GPU context unavailable");}
  auto image=std::make_shared<Impl::Image>();
  image->source=std::move(source);
  image->bo=gbm_bo_create(d->gbm,layout.pixels.width(),layout.pixels.height(),GBM_FORMAT_ARGB8888,
                         GBM_BO_USE_RENDERING|GBM_BO_USE_LINEAR);
  bool gpuReadSubmitted=false;
  const auto cleanup=[&](const char *s){
    // A submitted GPU read may still use the source: wait for the GPU before
    // destroying anything, then drop the lease (no indefinite quarantine).
    if(gpuReadSubmitted){glFinish();invalidate(s);}
    d->destroy(*image);
    sourceLease.reset();
    return reject(s);
  };
  if(!image->bo)return cleanup("owned GPU allocation failed");
  if(gbm_bo_get_plane_count(image->bo)!=1 || gbm_bo_get_modifier(image->bo)!=0)
    return cleanup("owned GPU allocation is not negotiated linear RGB");
  const int output=gbm_bo_get_fd(image->bo);
  image->output={layout.pixels,DmaBufArgb8888,{{output,gbm_bo_get_offset(image->bo,0),gbm_bo_get_stride(image->bo),0}}};
  if(output<0 || fcntl(output,F_SETFD,FD_CLOEXEC))return cleanup("owned GPU export FD failed");
  const auto bytes=validateDmaBufLayout(image->output,d->formats,reservation,why);
  if(!bytes)return cleanup("owned GPU span exceeds reserved allocation");
  image->native=d->import(image->output);
  if(image->native==EGL_NO_IMAGE_KHR || !d->texture(image->native,&image->texture,&image->fbo)){
    invalidate("owned GPU framebuffer import failed");return cleanup("owned GPU framebuffer import failed");
  }
  EGLImageKHR input=d->import(image->source->layout());GLuint texture=0,fbo=0;
  if(input==EGL_NO_IMAGE_KHR){invalidate("client dma-buf import failed");return cleanup("client dma-buf import failed");}
  bool copied=d->texture(input,&texture,&fbo);
  if(copied){
    gpuReadSubmitted=true;
    glBindFramebuffer(GL_READ_FRAMEBUFFER,fbo);glBindFramebuffer(GL_DRAW_FRAMEBUFFER,image->fbo);
    glBlitFramebuffer(0,0,layout.pixels.width(),layout.pixels.height(),0,0,layout.pixels.width(),layout.pixels.height(),
                      GL_COLOR_BUFFER_BIT,GL_NEAREST);
    if(layout.format==DmaBufXrgb8888){glColorMask(GL_FALSE,GL_FALSE,GL_FALSE,GL_TRUE);
      glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);}
    copied=glGetError()==GL_NO_ERROR;
  }
  if(fbo)glDeleteFramebuffers(1,&fbo);
  if(texture)glDeleteTextures(1,&texture);
  d->destroyImage(d->display,input);
  if(!copied){invalidate("GPU copy failed; device disabled");return cleanup("GPU copy failed; device disabled");}
  const EGLSyncKHR done=d->createSync(d->display,EGL_SYNC_NATIVE_FENCE_ANDROID,nullptr);
  if(done==EGL_NO_SYNC_KHR)return cleanup("GPU copy fence creation failed");
  glFlush();const int copyFence=d->fenceFd(d->display,done);
  const bool syncDestroyed=d->destroySync(d->display,done);
  if(copyFence<0 || !syncDestroyed || glGetError()!=GL_NO_ERROR){
    if(copyFence>=0)close(copyFence);
    return cleanup("GPU copy fence export/flush failed");
  }
  const quint64 id=++d->serial;
  d->images.insert(id,image);
  if(!d->lifecycle.add(id,reservation,copyFence,std::move(sourceLease))){
    d->images.remove(id);  // add() closed the fence
    return cleanup("GPU image registration failed");
  }
  return {CopyStatus::Submitted,id};
}
AcquireFenceStatus GeckoWaylandGpuDevice::poll(quint64 id){
  if(QThread::currentThread()!=thread())return AcquireFenceStatus::Invalid;
  d->lifecycle.drain();  // finish earlier releases whose copies completed
  switch(d->lifecycle.poll(id)){
    case GpuImageLifecycle::Result::Ready:return AcquireFenceStatus::Signaled;
    case GpuImageLifecycle::Result::Pending:return AcquireFenceStatus::Pending;
    case GpuImageLifecycle::Result::Failed:
      invalidate("GPU copy fence failed/invalid");
      return d->lifecycle.completionUnknown(id)?AcquireFenceStatus::Invalid:AcquireFenceStatus::Failed;
    default:return AcquireFenceStatus::Invalid;
  }
}
std::optional<OwnedDmaBufDescriptors> GeckoWaylandGpuDevice::exportReadyImage(quint64 id)const{
  if(QThread::currentThread()!=thread() || !d->initialized || !d->lifecycle.isReady(id) || !d->images.contains(id))return {};
  // The device keeps its own descriptors; the caller owns these duplicates.
  return OwnedDmaBufDescriptors::duplicate(d->images[id]->output,d->formats,64ULL*1024*1024);
}
GeckoWaylandGpuDevice::ReleaseStatus GeckoWaylandGpuDevice::releaseImage(quint64 id){
  if(QThread::currentThread()!=thread())return ReleaseStatus::Unknown;
  // Caller retains parent wl_buffer/presentation leases until Released. A
  // running copy is released later by poll(); an unobservable one never.
  switch(d->lifecycle.release(id)){
    case GpuImageLifecycle::Result::Released:return ReleaseStatus::Released;
    case GpuImageLifecycle::Result::Pending:return ReleaseStatus::Pending;
    case GpuImageLifecycle::Result::Failed:invalidate("GPU release fence invalid");return ReleaseStatus::Failed;
    default:return ReleaseStatus::Unknown;
  }
}
}

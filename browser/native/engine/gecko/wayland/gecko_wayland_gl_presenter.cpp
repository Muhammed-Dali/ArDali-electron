#include "gecko_wayland_gl_presenter.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QWindow>
#include <QtGui/qopenglcontext_platform.h>

#include <deque>

namespace dalinira::engine::wayland {

namespace {

const char kVertex[] =
    "attribute vec2 a_pos; attribute vec2 a_uv; varying vec2 v_uv;\n"
    "void main() { v_uv = a_uv; gl_Position = vec4(a_pos, 0.0, 1.0); }\n";
// opaque = 1 for XRGB sources: their alpha byte is undefined.
// Qt may create a desktop OpenGL context (GLSL 1.10: no precision qualifier)
// or an OpenGL ES one (precision required): both compile this.
const char kFragment[] =
    "#ifdef GL_ES\nprecision mediump float;\n#endif\n"
    "varying vec2 v_uv; uniform sampler2D u_tex; uniform float u_opaque;\n"
    "void main() { vec4 c = texture2D(u_tex, v_uv); gl_FragColor = vec4(c.rgb, max(c.a, u_opaque)); }\n";

// A presented dma-buf frame kept alive until the GPU finished sampling it.
struct HeldFrame {
  OwnedDmaBufDescriptors descriptors;
  EGLImageKHR image = EGL_NO_IMAGE_KHR;
  EGLSyncKHR fence = EGL_NO_SYNC_KHR;
};

}  // namespace

struct GeckoWaylandGlPresenter::Private {
  QWindow *window = nullptr;
  std::unique_ptr<QOpenGLContext> context;
  EGLDisplay display = EGL_NO_DISPLAY;
  PFNEGLCREATEIMAGEKHRPROC createImage = nullptr;
  PFNEGLDESTROYIMAGEKHRPROC destroyImage = nullptr;
  PFNEGLCREATESYNCKHRPROC createSync = nullptr;
  PFNEGLDESTROYSYNCKHRPROC destroySync = nullptr;
  PFNEGLCLIENTWAITSYNCKHRPROC clientWaitSync = nullptr;
  PFNGLEGLIMAGETARGETTEXTURE2DOESPROC imageTargetTexture = nullptr;
  GLuint program = 0, texture = 0;
  GLint aPos = -1, aUv = -1, uTex = -1, uOpaque = -1;
  std::deque<HeldFrame> held;  // presented frames, oldest first
  bool readback = false;
  bool displayLost = false;
  QString compileLog;

  QOpenGLFunctions *gl() const { return context->functions(); }

  GLuint compile(GLenum type, const char *source) {
    QOpenGLFunctions *f = gl();
    const GLuint shader = f->glCreateShader(type);
    f->glShaderSource(shader, 1, &source, nullptr);
    f->glCompileShader(shader);
    GLint ok = 0;
    f->glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
      char log[512] = {};
      f->glGetShaderInfoLog(shader, sizeof log - 1, nullptr, log);
      compileLog = QString::fromUtf8(log).trimmed().left(300);
      f->glDeleteShader(shader);
      return 0;
    }
    return shader;
  }

  // Destroys held frames whose fence signaled (or all of them, at teardown,
  // after glFinish). The newest frame is still on screen: kept.
  // A GPU that never signals must not pin one dma-buf copy per frame: past
  // this many held frames the context is finished and they are all retired.
  static constexpr size_t kMaxHeldFrames = 4;

  void retire(bool all) {
    if (!all && held.size() > kMaxHeldFrames) {
      gl()->glFinish();  // every earlier draw has completed
      while (held.size() > 1u) destroyFront();
      return;
    }
    while (held.size() > (all ? 0u : 1u)) {
      HeldFrame &h = held.front();
      if (!all && h.fence != EGL_NO_SYNC_KHR &&
          clientWaitSync(display, h.fence, 0, 0) != EGL_CONDITION_SATISFIED_KHR)
        return;
      destroyFront();
    }
  }

  // EGL images and syncs are display objects: no current context is needed.
  void destroyFront() {
    HeldFrame &h = held.front();
    if (!displayLost) {
      if (h.fence != EGL_NO_SYNC_KHR && destroySync && display != EGL_NO_DISPLAY) destroySync(display, h.fence);
      if (h.image != EGL_NO_IMAGE_KHR && destroyImage && display != EGL_NO_DISPLAY) destroyImage(display, h.image);
    }
    held.pop_front();  // always closes the duplicated DMA-BUF descriptors
  }

  void draw(const QRectF &target, const QSize &window, bool opaque) {
    QOpenGLFunctions *f = gl();
    const qreal dpr = this->window->devicePixelRatio();
    f->glViewport(0, 0, int(window.width() * dpr), int(window.height() * dpr));
    f->glClearColor(0, 0, 0, 0);
    f->glClear(GL_COLOR_BUFFER_BIT);
    const float x0 = float(target.left() / window.width() * 2 - 1);
    const float x1 = float(target.right() / window.width() * 2 - 1);
    const float y0 = float(1 - target.top() / window.height() * 2);
    const float y1 = float(1 - target.bottom() / window.height() * 2);
    const GLfloat vertices[] = {x0, y0, 0, 0, x1, y0, 1, 0, x0, y1, 0, 1, x1, y1, 1, 1};
    f->glUseProgram(program);
    f->glActiveTexture(GL_TEXTURE0);
    f->glBindTexture(GL_TEXTURE_2D, texture);
    f->glUniform1i(uTex, 0);
    f->glUniform1f(uOpaque, opaque ? 1.0f : 0.0f);
    f->glVertexAttribPointer(GLuint(aPos), 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), vertices);
    f->glVertexAttribPointer(GLuint(aUv), 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), vertices + 2);
    f->glEnableVertexAttribArray(GLuint(aPos));
    f->glEnableVertexAttribArray(GLuint(aUv));
    f->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  }

  QImage readFrame() {
    if (!readback) return {};
    const qreal dpr = window->devicePixelRatio();
    const QSize device = (QSizeF(window->size()) * dpr).toSize();
    QImage image(device, QImage::Format_RGBA8888_Premultiplied);
    if (image.isNull()) return {};  // allocation failed: never read into null
    gl()->glPixelStorei(GL_PACK_ALIGNMENT, 4);
    gl()->glReadPixels(0, 0, device.width(), device.height(), GL_RGBA, GL_UNSIGNED_BYTE, image.bits());
    image = image.flipped(Qt::Vertical);  // GL rows are bottom-up
    image.setDevicePixelRatio(dpr);
    return image;
  }
};

GeckoWaylandGlPresenter::GeckoWaylandGlPresenter() : d(std::make_unique<Private>()) {}

GeckoWaylandGlPresenter::~GeckoWaylandGlPresenter() {
  if (d->displayLost) {
    // Outer Wayland/EGL display is already dead: never call makeCurrent() or
    // EGL display teardown on a broken surface; only close owned DMA-BUF FDs.
    while (!d->held.empty()) d->destroyFront();
    d->window = nullptr;
    d->display = EGL_NO_DISPLAY;
    d->program = 0;
    d->texture = 0;
    return;
  }
  if (d->context && d->window && d->context->makeCurrent(d->window)) {
    d->gl()->glFinish();
    d->retire(true);
    if (d->texture) d->gl()->glDeleteTextures(1, &d->texture);
    if (d->program) d->gl()->glDeleteProgram(d->program);
    d->context->doneCurrent();
  } else if (d->display != EGL_NO_DISPLAY && d->destroyImage && d->destroySync) {
    // Qt's EGL display lives as long as the process: without a current
    // context the images and syncs are still destroyed (display objects),
    // otherwise each closed page would pin its last copies until exit.
    d->retire(true);
  }
}

bool GeckoWaylandGlPresenter::isValid() const { return !d->displayLost && d->program != 0; }

void GeckoWaylandGlPresenter::markDisplayLost() noexcept {
  d->displayLost = true;
  while (!d->held.empty()) d->destroyFront();
  d->window = nullptr;
  d->display = EGL_NO_DISPLAY;
  d->program = 0;
  d->texture = 0;
}

bool GeckoWaylandGlPresenter::isDisplayLost() const noexcept { return d->displayLost; }

size_t GeckoWaylandGlPresenter::heldFrameCountForTesting() const noexcept { return d->held.size(); }

void GeckoWaylandGlPresenter::retainDmaBufForTesting(OwnedDmaBufDescriptors descriptors) {
  if (d->displayLost) return;
  HeldFrame h;
  h.descriptors = std::move(descriptors);
  d->held.push_back(std::move(h));
}

bool GeckoWaylandGlPresenter::supported(QString *why) {
  if (qEnvironmentVariable("DALINIRA_WAYLAND_GL_PRESENT") == QLatin1String("0")) {
    if (why) *why = QStringLiteral("GL presentation disabled (DALINIRA_WAYLAND_GL_PRESENT=0)");
    return false;
  }
  QOpenGLContext probe;
  if (!probe.create()) {
    if (why) *why = QStringLiteral("GL presentation unavailable: no OpenGL context");
    return false;
  }
  auto *egl = probe.nativeInterface<QNativeInterface::QEGLContext>();
  if (!egl) {
    if (why) *why = QStringLiteral("GL presentation unavailable: the Qt context is not EGL");
    return false;
  }
  const char *extensions = eglQueryString(egl->display(), EGL_EXTENSIONS);
  const QList<QByteArray> ext = QByteArray(extensions ? extensions : "").split(' ');
  for (const char *need : {"EGL_EXT_image_dma_buf_import", "EGL_EXT_image_dma_buf_import_modifiers",
                           "EGL_KHR_fence_sync"})
    if (!ext.contains(QByteArray(need))) {
      if (why) *why = QStringLiteral("GL presentation unavailable: missing %1").arg(QLatin1String(need));
      return false;
    }
  return true;
}

bool GeckoWaylandGlPresenter::initialize(QWindow *window, QString *why) {
  const auto fail = [why](const QString &reason) {
    if (why) *why = QStringLiteral("GL presentation unavailable: ") + reason;
    return false;
  };
  if (d->displayLost) return fail(QStringLiteral("outer Wayland/EGL display lost"));
  if (!window || window->surfaceType() != QSurface::OpenGLSurface) return fail(QStringLiteral("not an OpenGL surface"));
  d->window = window;
  d->readback = qEnvironmentVariable("DALINIRA_WAYLAND_GL_READBACK") == QLatin1String("1");
  d->context = std::make_unique<QOpenGLContext>();
  d->context->setFormat(window->requestedFormat());
  if (!d->context->create()) return fail(QStringLiteral("context creation failed"));
  auto *egl = d->context->nativeInterface<QNativeInterface::QEGLContext>();
  if (!egl) return fail(QStringLiteral("the Qt context is not EGL"));
  d->display = egl->display();
  const char *extensions = eglQueryString(d->display, EGL_EXTENSIONS);
  const QByteArray ext(extensions ? extensions : "");
  for (const char *need : {"EGL_EXT_image_dma_buf_import", "EGL_EXT_image_dma_buf_import_modifiers",
                           "EGL_KHR_fence_sync"})
    if (!ext.split(' ').contains(QByteArray(need))) return fail(QStringLiteral("missing %1").arg(QLatin1String(need)));
  d->createImage = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
  d->destroyImage = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
  d->createSync = reinterpret_cast<PFNEGLCREATESYNCKHRPROC>(eglGetProcAddress("eglCreateSyncKHR"));
  d->destroySync = reinterpret_cast<PFNEGLDESTROYSYNCKHRPROC>(eglGetProcAddress("eglDestroySyncKHR"));
  d->clientWaitSync = reinterpret_cast<PFNEGLCLIENTWAITSYNCKHRPROC>(eglGetProcAddress("eglClientWaitSyncKHR"));
  d->imageTargetTexture =
      reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
  if (!d->createImage || !d->destroyImage || !d->createSync || !d->destroySync || !d->clientWaitSync ||
      !d->imageTargetTexture)
    return fail(QStringLiteral("EGL/GL entry points unavailable"));
  if (!d->context->makeCurrent(window)) return fail(QStringLiteral("makeCurrent failed"));
  QOpenGLFunctions *f = d->gl();
  const GLuint vs = d->compile(GL_VERTEX_SHADER, kVertex);
  const GLuint fs = d->compile(GL_FRAGMENT_SHADER, kFragment);
  if (!vs || !fs) {
    d->context->doneCurrent();
    return fail(QStringLiteral("shader compilation failed (%1, %2)")
                    .arg(d->context->isOpenGLES() ? QStringLiteral("GLES") : QStringLiteral("desktop GL"), d->compileLog));
  }
  const GLuint program = f->glCreateProgram();
  f->glAttachShader(program, vs);
  f->glAttachShader(program, fs);
  f->glLinkProgram(program);
  f->glDeleteShader(vs);
  f->glDeleteShader(fs);
  GLint linked = 0;
  f->glGetProgramiv(program, GL_LINK_STATUS, &linked);
  if (!linked) {
    f->glDeleteProgram(program);
    d->context->doneCurrent();
    return fail(QStringLiteral("program link failed"));
  }
  d->aPos = f->glGetAttribLocation(program, "a_pos");
  d->aUv = f->glGetAttribLocation(program, "a_uv");
  d->uTex = f->glGetUniformLocation(program, "u_tex");
  d->uOpaque = f->glGetUniformLocation(program, "u_opaque");
  f->glGenTextures(1, &d->texture);
  f->glBindTexture(GL_TEXTURE_2D, d->texture);
  f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  d->program = program;
  d->context->doneCurrent();
  return true;
}

bool GeckoWaylandGlPresenter::presentDmaBuf(OwnedDmaBufDescriptors descriptors, const QRectF &source,
                                            const QRectF &target, QString *why) {
  if (d->displayLost || !d->window || !d->context) {
    ++counters_.drawFailures;
    if (why) *why = QStringLiteral("GL presentation: outer Wayland/EGL display lost");
    return false;
  }
  const DmaBufLayout &layout = descriptors.layout();
  if (!isValid() || layout.planes.size() != 1 || layout.pixels.isEmpty() ||
      (layout.format != DmaBufArgb8888 && layout.format != DmaBufXrgb8888)) {
    ++counters_.importFailures;
    if (why) *why = QStringLiteral("GL presentation: unsupported dma-buf layout");
    return false;
  }
  if (!d->context->makeCurrent(d->window)) {
    ++counters_.drawFailures;
    if (why) *why = QStringLiteral("GL presentation: makeCurrent failed");
    return false;
  }
  const DmaBufPlane &plane = layout.planes.first();
  const EGLint attributes[] = {
      EGL_WIDTH, layout.pixels.width(), EGL_HEIGHT, layout.pixels.height(),
      EGL_LINUX_DRM_FOURCC_EXT, EGLint(layout.format),
      EGL_DMA_BUF_PLANE0_FD_EXT, plane.fd,
      EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGLint(plane.offset),
      EGL_DMA_BUF_PLANE0_PITCH_EXT, EGLint(plane.stride),
      EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGLint(plane.modifier & 0xffffffffu),
      EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGLint(plane.modifier >> 32),
      EGL_NONE};
  const EGLImageKHR image = d->createImage(d->display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attributes);
  if (image == EGL_NO_IMAGE_KHR) {
    ++counters_.importFailures;
    d->context->doneCurrent();
    if (why) *why = QStringLiteral("GL presentation: eglCreateImage failed (0x%1)").arg(eglGetError(), 0, 16);
    return false;
  }
  QOpenGLFunctions *f = d->gl();
  f->glBindTexture(GL_TEXTURE_2D, d->texture);
  d->imageTargetTexture(GL_TEXTURE_2D, image);
  // The whole copy is the page buffer; source selects its viewport.
  Q_UNUSED(source);
  d->draw(target, d->window->size(), layout.format == DmaBufXrgb8888);
  if (f->glGetError() != GL_NO_ERROR) {
    ++counters_.drawFailures;
    d->destroyImage(d->display, image);
    d->context->doneCurrent();
    if (why) *why = QStringLiteral("GL presentation: draw failed");
    return false;
  }
  readback_ = d->readFrame();
  d->context->swapBuffers(d->window);
  HeldFrame held;
  held.descriptors = std::move(descriptors);
  held.image = image;
  held.fence = d->createSync(d->display, EGL_SYNC_FENCE_KHR, nullptr);
  d->held.push_back(std::move(held));
  d->retire(false);
  ++counters_.dmabufFrames;
  d->context->doneCurrent();
  return true;
}

bool GeckoWaylandGlPresenter::presentImage(const QImage &frame, QString *why) {
  if (d->displayLost) {
    ++counters_.drawFailures;
    if (why) *why = QStringLiteral("GL presentation: outer Wayland/EGL display lost");
    return false;
  }
  if (!d->window || !d->context || !isValid() || frame.isNull() ||
      !d->context->makeCurrent(d->window)) {
    ++counters_.drawFailures;
    if (why) *why = QStringLiteral("GL presentation: image frame not presentable");
    return false;
  }
  const QImage rgba = frame.convertToFormat(QImage::Format_RGBA8888_Premultiplied);
  QOpenGLFunctions *f = d->gl();
  f->glBindTexture(GL_TEXTURE_2D, d->texture);
  f->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  f->glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, rgba.width(), rgba.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                  rgba.constBits());
  d->draw(QRectF(QPointF(), QSizeF(d->window->size())), d->window->size(), false);
  if (f->glGetError() != GL_NO_ERROR) {
    ++counters_.drawFailures;
    d->context->doneCurrent();
    if (why) *why = QStringLiteral("GL presentation: image draw failed");
    return false;
  }
  readback_ = d->readFrame();
  d->context->swapBuffers(d->window);
  d->retire(false);
  ++counters_.imageFrames;
  d->context->doneCurrent();
  return true;
}

}  // namespace dalinira::engine::wayland

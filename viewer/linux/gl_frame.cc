#include "remote_desktop/viewer/linux/gl_frame.h"

#include <epoxy/gl.h>

#include <algorithm>
#include <cmath>

#include "base/compiler_specific.h"
#include "base/logging.h"

namespace remote_desktop {
namespace {
constexpr char kVertex[] = R"(
out vec2 uv;
void main() {
  vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
  uv = vec2(p.x, 1.0 - p.y);
  gl_Position = vec4(2.0 * p - 1.0, 0.0, 1.0);
})";

// Integrate the source texels covered by each destination pixel. At most four
// texels per axis overlap. Combine neighboring weights into bilinear samples.
constexpr char kFragment[] = R"(
// Catmull-Rom weights for the four texels around a source position.
vec4 cubicWeights(float t) {
  float t2 = t * t, t3 = t2 * t;
  return vec4(-0.5*t + t2 - 0.5*t3, 1.0 - 2.5*t2 + 1.5*t3,
            0.5*t + 2.0*t2 - 1.5*t3, -0.5*t2 + 0.5*t3);
}

uniform sampler2D frame;
uniform int level;
uniform vec2 footprint;
in vec2 uv;
out vec4 color;
void main() {
  vec2 size = vec2(textureSize(frame, level));
  if (all(equal(footprint, vec2(1.0)))) {
    color = vec4(texelFetch(frame, ivec2(uv * size), 0).bgr, 1.0);
    return;
  }
  if (all(lessThanEqual(footprint, vec2(1.0)))) {
    vec2 center = uv * size - 0.5;
    ivec2 first = ivec2(floor(center)) - 1;
    vec4 wx = cubicWeights(fract(center.x)), wy = cubicWeights(fract(center.y));
    vec3 rgb = vec3(0.0);
    for (int y = 0; y < 4; ++y) {
      for (int x = 0; x < 4; ++x) {
        ivec2 texel = clamp(first + ivec2(x, y), ivec2(0), ivec2(size) - 1);
        rgb += texelFetch(frame, texel, 0).bgr * wx[x] * wy[y];
      }
    }
    color = vec4(rgb, 1.0);
    return;
  }
  vec2 lo = uv * size - 0.5 * footprint;
  vec2 base = floor(lo);
  vec2 end = lo - base + footprint;
  vec2 w0 = min(1.0 - (lo - base), footprint);
  vec2 w1 = clamp(end - 1.0, 0.0, 1.0);
  vec2 w2 = clamp(end - 2.0, 0.0, 1.0);
  vec2 w3 = clamp(end - 3.0, 0.0, 1.0);
  vec2 a = w0 + w1, b = w2 + w3;
  vec2 p = (base + 0.5 + w1 / max(a, vec2(0.00001))) / size;
  vec2 q = (base + 2.5 + w3 / max(b, vec2(0.00001))) / size;
  vec4 sum = a.x*a.y*textureLod(frame,p,float(level))
           + b.x*a.y*textureLod(frame,vec2(q.x,p.y),float(level))
           + a.x*b.y*textureLod(frame,vec2(p.x,q.y),float(level))
           + b.x*b.y*textureLod(frame,q,float(level));
  color = vec4(sum.bgr / (footprint.x * footprint.y), 1.0);
})";

// libepoxy dispatches through driver function pointers supplied outside the
// binary.
DISABLE_CFI_ICALL
GLuint Compile(GLenum type, const char* body) {
  GLuint shader = glCreateShader(type);
  const char* parts[] = {
      epoxy_is_desktop_gl()
          ? "#version 150\n"
          : "#version 300 es\nprecision highp float;\nprecision highp int;\n",
      body};
  glShaderSource(shader, 2, parts, nullptr);
  glCompileShader(shader);
  GLint ok = 0;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    glDeleteShader(shader);
    return 0;
  }
  return shader;
}
}  // namespace

DISABLE_CFI_ICALL
bool GlFrame::Paint(const uint8_t* pixels,
                    int width,
                    int height,
                    int stride,
                    uint64_t serial,
                    VideoRect rect,
                    int scale,
                    int canvas_height) {
  if (!pixels || width <= 0 || height <= 0 || stride / 4 < width ||
      stride % 4) {
    return false;
  }
  // GL errors belong to the current context and can predate this paint.
  // Bound the drain so a lost or malfunctioning context cannot spin forever.
  for (int count = 0;; ++count) {
    const GLenum error = glGetError();
    if (error == GL_NO_ERROR) {
      break;
    }
    LOG(WARNING) << "OpenGL error before Viewer paint: " << error;
    if (error == GL_CONTEXT_LOST || count == 7) {
      return false;
    }
  }
  if (!program_) {
    GLuint vert = Compile(GL_VERTEX_SHADER, kVertex);
    GLuint frag = Compile(GL_FRAGMENT_SHADER, kFragment);
    if (vert && frag) {
      program_ = glCreateProgram();
      glAttachShader(program_, vert);
      glAttachShader(program_, frag);
      glLinkProgram(program_);
    }
    glDeleteShader(vert);
    glDeleteShader(frag);
    GLint linked = 0;
    if (program_) {
      glGetProgramiv(program_, GL_LINK_STATUS, &linked);
    }
    if (!linked) {
      return false;
    }
    footprint_uniform_ = glGetUniformLocation(program_, "footprint");
    level_uniform_ = glGetUniformLocation(program_, "level");
    glGenVertexArrays(1, &vao_);
    glGenTextures(1, &texture_);
  }
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, texture_);
  const int dw = std::lround(rect.width * scale);
  const int dh = std::lround(rect.height * scale);
  if (dw <= 0 || dh <= 0) {
    return false;
  }
  const bool resized = width_ != width || height_ != height;
  if (resized) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                    GL_LINEAR_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    width_ = width;
    height_ = height;
  }
  if (resized || serial != uploaded_) {
    glPixelStorei(GL_UNPACK_ROW_LENGTH, stride / 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA,
                    GL_UNSIGNED_BYTE, pixels);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    uploaded_ = serial;
    levels_ = 0;
  }
  int level = 0;
  while ((width >> level) / double(dw) > 3 ||
         (height >> level) / double(dh) > 3) {
    ++level;
  }
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, level);
  if (level > levels_) {
    glGenerateMipmap(GL_TEXTURE_2D);
    levels_ = level;
  }
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glViewport(std::lround(rect.x * scale),
             canvas_height - std::lround(rect.y * scale) - dh, dw, dh);
  glUseProgram(program_);
  glUniform1i(level_uniform_, level);
  glUniform2f(footprint_uniform_, std::max(1, width >> level) / float(dw),
              std::max(1, height >> level) / float(dh));
  glBindVertexArray(vao_);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  glBindVertexArray(0);
  glUseProgram(0);
  glBindTexture(GL_TEXTURE_2D, 0);
  return glGetError() == GL_NO_ERROR;
}

DISABLE_CFI_ICALL
void GlFrame::Release() {
  glDeleteTextures(1, &texture_);
  glDeleteVertexArrays(1, &vao_);
  if (program_) {
    glDeleteProgram(program_);
  }
  *this = GlFrame();
}
}  // namespace remote_desktop

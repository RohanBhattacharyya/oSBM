#include "StarRenderer_opengl.hpp"
#include <atomic>
#include "StarJsonExtra.hpp"
#include "StarCasting.hpp"
#include "StarLogging.hpp"
#include "StarMemoryUsage.hpp"
#ifdef STAR_SYSTEM_SWITCH
#include <sys/stat.h>
#endif

#include <cstring>
#include <cmath>

namespace Star {

size_t const MultiTextureCount = 4;

#ifdef STAR_SYSTEM_SWITCH
// Per-frame GL call volume counters ([perf-gl]); translated/mobile drivers pay
// a fixed cost per GL call, so call count is the metric that matters.
std::atomic<int64_t> g_glDrawCalls{0}, g_glTextureBinds{0};
std::atomic<int64_t> g_glBufferReuses{0}, g_glBufferReallocs{0};
std::atomic<int64_t> g_glTextureNews{0}, g_glTextureDels{0};
// Bytes pushed to the driver per window: vertex buffers vs texture updates.
std::atomic<int64_t> g_glBufferUploadBytes{0}, g_glTexUploadBytes{0};
// GPU elapsed time from EXT_disjoint_timer_query (ns accumulated + samples).
std::atomic<int64_t> g_glGpuNs{0}, g_glGpuSamples{0};
#ifndef GL_TIME_ELAPSED_EXT
#define GL_TIME_ELAPSED_EXT 0x88BF
#endif
#endif

void setMobileStartupStatus(String const& status);

namespace {

#if defined(STAR_SYSTEM_IOS)
GLenum constexpr FrameBufferTextureFormat = GL_RGBA;
#else
GLenum constexpr FrameBufferTextureFormat = GL_RGB;
#endif

Vec2U framebufferTextureSize(Vec2U size, unsigned sizeDiv, float sizeMul = 1.0f) {
  sizeMul = std::max(0.05f, sizeMul);
  return {
    std::max(1u, (unsigned)((size[0] / std::max(1u, sizeDiv)) * sizeMul)),
    std::max(1u, (unsigned)((size[1] / std::max(1u, sizeDiv)) * sizeMul))
  };
}

bool supportsLinearFloatTextures() {
#if defined(STAR_SYSTEM_ANDROID) || defined(STAR_SYSTEM_IOS) || defined(STAR_SYSTEM_SWITCH)
  static bool initialized = false;
  static bool supported = false;

  if (!initialized) {
    initialized = true;
    if (auto extensions = reinterpret_cast<char const*>(glGetString(GL_EXTENSIONS)))
      supported = std::strstr(extensions, "GL_OES_texture_float_linear") != nullptr;

    if (!supported)
      Logger::info("OpenGL ES device does not report GL_OES_texture_float_linear; using half-float storage for linear-filtered float textures");
  }

  return supported;
#else
  return true;
#endif
}

bool supportsHdrFramebuffers() {
#if defined(STAR_SYSTEM_ANDROID) || defined(STAR_SYSTEM_IOS) || defined(STAR_SYSTEM_SWITCH)
  // Float textures are core GLES 3, but rendering into them is optional.
  auto extensions = reinterpret_cast<char const*>(glGetString(GL_EXTENSIONS));
  return extensions && (std::strstr(extensions, "GL_EXT_color_buffer_float")
      || std::strstr(extensions, "GL_EXT_color_buffer_half_float"));
#else
  return true;
#endif
}

void setTextureFiltering(TextureFiltering filtering) {
  if (filtering == TextureFiltering::Nearest) {
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  } else {
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  }
}

String normalizeShaderSource(String const& sourceText, GLenum type) {
  _unused(type);
  String adjusted = sourceText.trimBeg();

#if defined(STAR_SYSTEM_ANDROID) || defined(STAR_SYSTEM_IOS) || defined(STAR_SYSTEM_SWITCH)
  size_t newline = adjusted.find('\n');
  String versionLine = newline == NPos ? adjusted : adjusted.substr(0, newline);
  if (versionLine.beginsWith("#version ") && !versionLine.contains("es")) {
    if (newline == NPos)
      adjusted = "#version 300 es\n";
    else
      adjusted = String("#version 300 es\n") + adjusted.substr(newline + 1);
  }

  if (!adjusted.contains("precision ")) {
    size_t firstLineEnd = adjusted.find('\n');
    String precisionBlock = "precision highp float;\nprecision highp int;\n";
    if (firstLineEnd == NPos)
      adjusted += "\n" + precisionBlock;
    else
      adjusted = adjusted.substr(0, firstLineEnd + 1) + precisionBlock + adjusted.substr(firstLineEnd + 1);
  }
#endif

  return adjusted;
}

}

#if defined(STAR_SYSTEM_ANDROID) || defined(STAR_SYSTEM_IOS) || defined(STAR_SYSTEM_SWITCH)
char const* DefaultVertexShader = R"SHADER(
#version 300 es
precision highp float;
precision highp int;

uniform vec2 textureSize0;
uniform vec2 textureSize1;
uniform vec2 textureSize2;
uniform vec2 textureSize3;
uniform vec2 screenSize;
uniform mat3 vertexTransform;

in vec2 vertexPosition;
in vec4 vertexColor;
in vec2 vertexTextureCoordinate;
in int vertexData;

out vec2 fragmentTextureCoordinate;
flat out int fragmentTextureIndex;
out vec4 fragmentColor;

void main() {
  vec2 screenPosition = (vertexTransform * vec3(vertexPosition, 1.0)).xy;
  if (((vertexData >> 3) & 0x1) == 1)
    screenPosition.x = round(screenPosition.x);
  if (((vertexData >> 4) & 0x1) == 1)
    screenPosition.y = round(screenPosition.y);
  gl_Position = vec4(screenPosition / screenSize * 2.0 - 1.0, 0.0, 1.0);
  int vertexTextureIndex = vertexData & 0x3;
  if (vertexTextureIndex == 3)
    fragmentTextureCoordinate = vertexTextureCoordinate / textureSize3;
  else if (vertexTextureIndex == 2)
    fragmentTextureCoordinate = vertexTextureCoordinate / textureSize2;
  else if (vertexTextureIndex == 1)
    fragmentTextureCoordinate = vertexTextureCoordinate / textureSize1;
  else
    fragmentTextureCoordinate = vertexTextureCoordinate / textureSize0;

  fragmentTextureIndex = vertexTextureIndex;
  fragmentColor = vertexColor;
}
)SHADER";
#else
char const* DefaultVertexShader = R"SHADER(
#version 140

uniform vec2 textureSize0;
uniform vec2 textureSize1;
uniform vec2 textureSize2;
uniform vec2 textureSize3;
uniform vec2 screenSize;
uniform mat3 vertexTransform;

in vec2 vertexPosition;
in vec4 vertexColor;
in vec2 vertexTextureCoordinate;
in int vertexData;

out vec2 fragmentTextureCoordinate;
flat out int fragmentTextureIndex;
out vec4 fragmentColor;

void main() {
  vec2 screenPosition = (vertexTransform * vec3(vertexPosition, 1.0)).xy;
  if (((vertexData >> 3) & 0x1) == 1)
    screenPosition.x = round(screenPosition.x);
  if (((vertexData >> 4) & 0x1) == 1)
    screenPosition.y = round(screenPosition.y);
  gl_Position = vec4(screenPosition / screenSize * 2.0 - 1.0, 0.0, 1.0);
  int vertexTextureIndex = vertexData & 0x3;
  if (vertexTextureIndex == 3)
    fragmentTextureCoordinate = vertexTextureCoordinate / textureSize3;
  else if (vertexTextureIndex == 2)
    fragmentTextureCoordinate = vertexTextureCoordinate / textureSize2;
  else if (vertexTextureIndex == 1)
    fragmentTextureCoordinate = vertexTextureCoordinate / textureSize1;
  else
    fragmentTextureCoordinate = vertexTextureCoordinate / textureSize0;

  fragmentTextureIndex = vertexTextureIndex;
  fragmentColor = vertexColor;
}
)SHADER";
#endif

#if defined(STAR_SYSTEM_ANDROID) || defined(STAR_SYSTEM_IOS) || defined(STAR_SYSTEM_SWITCH)
char const* DefaultFragmentShader = R"SHADER(
#version 300 es
precision highp float;
precision highp int;

uniform sampler2D texture0;
uniform sampler2D texture1;
uniform sampler2D texture2;
uniform sampler2D texture3;

in vec2 fragmentTextureCoordinate;
flat in int fragmentTextureIndex;
in vec4 fragmentColor;

out vec4 outColor;

void main() {
  vec4 texColor;
  if (fragmentTextureIndex == 3)
    texColor = texture(texture3, fragmentTextureCoordinate);
  else if (fragmentTextureIndex == 2)
    texColor = texture(texture2, fragmentTextureCoordinate);
  else if (fragmentTextureIndex == 1)
    texColor = texture(texture1, fragmentTextureCoordinate);
  else
    texColor = texture(texture0, fragmentTextureCoordinate);

  if (texColor.a <= 0.0)
    discard;

  outColor = texColor * fragmentColor;
}
)SHADER";
#else
char const* DefaultFragmentShader = R"SHADER(
#version 140

uniform sampler2D texture0;
uniform sampler2D texture1;
uniform sampler2D texture2;
uniform sampler2D texture3;

in vec2 fragmentTextureCoordinate;
flat in int fragmentTextureIndex;
in vec4 fragmentColor;

out vec4 outColor;

void main() {
  vec4 texColor;
  if (fragmentTextureIndex == 3)
    texColor = texture(texture3, fragmentTextureCoordinate);
  else if (fragmentTextureIndex == 2)
    texColor = texture(texture2, fragmentTextureCoordinate);
  else if (fragmentTextureIndex == 1)
    texColor = texture(texture1, fragmentTextureCoordinate);
  else
    texColor = texture(texture0, fragmentTextureCoordinate);

  if (texColor.a <= 0.0)
    discard;

  outColor = texColor * fragmentColor;
}
)SHADER";
#endif

/*
static void GLAPIENTRY GlMessageCallback(GLenum, GLenum type, GLuint, GLenum, GLsizei, const GLchar* message, const void* renderer) {
  if (type == GL_DEBUG_TYPE_ERROR) {
    Logger::error("GL ERROR: {}", message);
    __debugbreak();
  }
}
*/

void flushPooledGlObjects(bool deleteObjects);
extern EnumMap<BoolSettingMode> const BoolSettingModeNames{
  {BoolSettingMode::Enabled, "Enabled"},
  {BoolSettingMode::FromSetting, "FromSetting"},
  {BoolSettingMode::Disabled, "Disabled"}
};

bool settingModeValue(BoolSettingMode const& mode, bool const& setting) {
  if (mode == BoolSettingMode::FromSetting) {
    return setting;
  } else {
    return mode == BoolSettingMode::Enabled;
  }
}

OpenGlRenderer::OpenGlRenderer() {
  // Discard (without glDelete) any pooled object ids from a previous, now-dead context.
  flushPooledGlObjects(false);
  auto glewResult = glewInit();
  if (glewResult != GLEW_OK && glewResult != GLEW_ERROR_NO_GLX_DISPLAY)
    throw RendererException::format("Could not initialize GLEW: {}", (char*)glewGetErrorString(glewResult));

  Logger::info("OpenGL version: '{}' vendor: '{}' renderer: '{}' shader: '{}'",
      (const char*)glGetString(GL_VERSION),
      (const char*)glGetString(GL_VENDOR),
      (const char*)glGetString(GL_RENDERER),
      (const char*)glGetString(GL_SHADING_LANGUAGE_VERSION));

  glClearColor(0.0, 0.0, 0.0, 1.0);
  glEnable(GL_BLEND);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  glDisable(GL_DEPTH_TEST);
  if (GLEW_VERSION_4_3) {
    //glEnable(GL_DEBUG_OUTPUT);
    //glDebugMessageCallback(GlMessageCallback, this);
  }

  m_whiteTexture = createGlTexture(Image::filled({1, 1}, Vec4B(255, 255, 255, 255), PixelFormat::RGBA32),
      TextureAddressing::Clamp,
      TextureFiltering::Nearest);
  m_immediateRenderBuffer = createGlRenderBuffer();

  loadEffectConfig("internal", JsonObject(), {{"vertex", DefaultVertexShader}, {"fragment", DefaultFragmentShader}});

  m_limitTextureGroupSize = false;
  m_useMultiTexturing = true;
  m_multiSampling = false;
  m_hdrSetting = true;

  logGlErrorSummary("OpenGL errors during renderer initialization");
}

OpenGlRenderer::~OpenGlRenderer() {
  for (auto& effect : m_effects)
    glDeleteProgram(effect.second.program);

  m_immediateRenderBuffer.reset();
  for (auto& fence : m_frameFences) {
    if (fence) {
      glDeleteSync(fence);
      fence = nullptr;
    }
  }
  flushPooledGlObjects(true);
  m_frameBuffers.clear();
  logGlErrorSummary("OpenGL errors during shutdown");
}

String OpenGlRenderer::rendererId() const {
  return "OpenGL20";
}

Vec2U OpenGlRenderer::screenSize() const {
  return m_screenSize;
}

OpenGlRenderer::GlFrameBuffer::GlFrameBuffer(Json const& fbConfig) : config(fbConfig) {
  setMobileStartupStatus("Renderer: creating framebuffer texture...");
  texture = make_ref<GlLoneTexture>();
  texture->textureFiltering = TextureFiltering::Nearest;
  texture->textureAddressing = TextureAddressing::Clamp;
  texture->textureSize = {0, 0};
  glGenTextures(1, &texture->textureId);
#ifdef STAR_SYSTEM_SWITCH
  g_glTextureNews.fetch_add(1, std::memory_order_relaxed);
#endif
  if (texture->textureId == 0)
    throw RendererException("Could not generate OpenGL texture for framebuffer");

  clear = config.getBool("clear",true);
  
  multisample = GLEW_VERSION_4_0 ? config.getUInt("multisample", 0) : 0;
  GLenum target = multisample ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
  glBindTexture(target, texture->glTextureId());
  
  hdrMode = BoolSettingModeNames.getLeft(config.getString("hdr","Disabled"));
  bool hdr = settingModeValue(hdrMode,config.getBool("hdrSetting",false)) && supportsHdrFramebuffers();
  alpha = config.getBool("alpha",false) || multisample;

  sizeDiv = std::max(1u, (unsigned)config.getUInt("sizeDiv", 1));
  sizeMul = config.getFloat("sizeMul", 1.0f);
  preserve = config.getBool("preserve", false);
  premultiplied = config.getBool("premultiplied", false);
  // A premultiplied overlay buffer must carry real destination alpha
  // (coverage); the platform default framebuffer format may be GL_RGB.
  alpha = alpha || premultiplied || FrameBufferTextureFormat == GL_RGBA;
#if defined(STAR_SYSTEM_ANDROID) || defined(STAR_SYSTEM_IOS) || defined(STAR_SYSTEM_SWITCH)
  // GLES float color-buffer extensions guarantee RGBA16F, not RGB16F.
  alpha = alpha || hdr;
#endif
  textureFormat = alpha ? GL_RGBA : GL_RGB;
  Vec2U size = framebufferTextureSize({256, 256}, sizeDiv, sizeMul);
  if (auto oSize = config.optArray("size")) {
    overrideSize = jsonToVec2U(*oSize);
    size = *overrideSize;
  }

  if (multisample) {
    auto internalFormat =  hdr ? GL_RGBA16F : GL_RGBA8;
    
    glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, multisample, internalFormat, size[0], size[1], GL_TRUE);
  } else {
    auto format = alpha ? GL_RGBA : GL_RGB;
    auto internalFormat =  hdr ? 
        (alpha ? GL_RGBA16F : GL_RGB16F) :
        (alpha ? GL_RGBA8 : GL_RGB8);
    auto type = hdr ? GL_FLOAT : GL_UNSIGNED_BYTE;
    
    glTexImage2D(
      GL_TEXTURE_2D, 0, internalFormat, size[0], size[1], 0, format, type, NULL);
  }
  // Track the allocated size on the texture object: a framebuffer texture
  // drawn as an ordinary textured quad (e.g. compositeFrameBufferToCurrent)
  // derives its UV extents from texture->size(), which was left at (0,0) --
  // making any such draw sample a single corner texel.
  texture->textureSize = size;
  auto addressing = TextureAddressingNames.getLeft(config.getString("textureAddressing", "clamp"));
  auto filtering = TextureFilteringNames.getLeft(config.getString("textureFiltering", "nearest"));
  if (!multisample) {
    if (addressing == TextureAddressing::Clamp) {
      glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    } else {
      glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }
    if (filtering == TextureFiltering::Nearest) {
      glTexParameterf(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameterf(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    } else {
      glTexParameterf(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameterf(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
  }

  glGenFramebuffers(1, &id);
  if (!id)
    throw RendererException("Failed to create OpenGL framebuffer");

  glBindFramebuffer(GL_FRAMEBUFFER, id);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, texture->glTextureId(), 0);

  auto framebufferStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (framebufferStatus != GL_FRAMEBUFFER_COMPLETE)
    throw RendererException("OpenGL framebuffer is not complete!");
}

void OpenGlRenderer::GlFrameBuffer::makeAlt(Vec2U const& screenSize) {
  // Bott: ...this is a lot of repeated code. unfortunately it's also rather difficult to make it not repeated.
  altTexture = make_ref<GlLoneTexture>();
  altTexture->textureFiltering = TextureFiltering::Nearest;
  altTexture->textureAddressing = TextureAddressing::Clamp;
  altTexture->textureSize = {0, 0};
  glGenTextures(1, &altTexture->textureId);
  if (altTexture->textureId == 0)
    throw RendererException("Could not generate OpenGL texture for framebuffer");

  
  GLenum target = multisample ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
  glBindTexture(target, altTexture->glTextureId());
  
  bool hdr = settingModeValue(hdrMode,config.getBool("hdrSetting",false)) && supportsHdrFramebuffers();

  Vec2U size = overrideSize ? *overrideSize : framebufferTextureSize(screenSize, sizeDiv, sizeMul);
  altTexture->textureSize = size;

  if (multisample) {
    auto internalFormat =  hdr ? GL_RGBA16F : GL_RGBA8;
    
    glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, multisample, internalFormat, size[0], size[1], GL_TRUE);
  } else {
    auto format = alpha ? GL_RGBA : GL_RGB;
    auto internalFormat =  hdr ? 
        (alpha ? GL_RGBA16F : GL_RGB16F) :
        (alpha ? GL_RGBA8 : GL_RGB8);
    auto type = hdr ? GL_FLOAT : GL_UNSIGNED_BYTE;
    
    glTexImage2D(
      GL_TEXTURE_2D, 0, internalFormat, size[0], size[1], 0, format, type, NULL);
  }
  auto addressing = TextureAddressingNames.getLeft(config.getString("textureAddressing", "clamp"));
  auto filtering = TextureFilteringNames.getLeft(config.getString("textureFiltering", "nearest"));
  if (!multisample) {
    if (addressing == TextureAddressing::Clamp) {
      glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    } else {
      glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_REPEAT);
    }
    if (filtering == TextureFiltering::Nearest) {
      glTexParameterf(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameterf(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    } else {
      glTexParameterf(target, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      glTexParameterf(target, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }
  }

  altId = 0;
  glGenFramebuffers(1, &altId);
  if (!altId)
    throw RendererException("Failed to create OpenGL framebuffer");

  glBindFramebuffer(GL_FRAMEBUFFER, altId);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, target, altTexture->glTextureId(), 0);

  auto framebufferStatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
  if (framebufferStatus != GL_FRAMEBUFFER_COMPLETE)
    throw RendererException("OpenGL framebuffer is not complete!");
  
  hasAlt = true;
}

void OpenGlRenderer::GlFrameBuffer::swap() {
  if (!hasAlt)
    throw RendererException("Attempting to swap framebuffer without an alt!");
  
  std::swap(id,altId);
  std::swap(texture,altTexture);
  justSwapped = true;
}

OpenGlRenderer::GlFrameBuffer::~GlFrameBuffer() {
  glDeleteFramebuffers(1, &id);
  if (hasAlt)
    glDeleteFramebuffers(1, &altId);
  texture.reset();
  altTexture.reset();
}

void OpenGlRenderer::loadConfig(Json const& config) {
  setMobileStartupStatus("Renderer: resetting framebuffer configuration...");
  m_frameBuffers.clear();
  m_currentFrameBuffer.reset();
  m_currentEffect = nullptr;

  // Release references to old framebuffer attachments. Ordinary effect
  // textures (including static mod textures) must survive HDR/MSAA changes.
  for (auto& effect : m_effects) {
    for (auto const& attachment : effect.second.config.getArray("frameBufferTextures", {})) {
      if (auto texture = effect.second.textures.ptr(attachment.getString("texture")))
        texture->textureValue.reset();
    }
  }

  for (auto& pair : config.getObject("frameBuffers", {})) {
    setMobileStartupStatus(strf("Renderer: creating framebuffer {}...", pair.first));
    Json config = pair.second;
    config = config.set("multisample", m_multiSampling);
    config = config.set("hdrSetting", m_hdrSetting);
    Logger::info("Creating framebuffer {}", pair.first);
    auto buf = make_ref<GlFrameBuffer>(config);
    if (config.getBool("double",false)) {
      buf->makeAlt();
    }
    m_frameBuffers[pair.first] = buf;

  }
  setScreenSize(m_screenSize);
  m_config = config;
  glBindFramebuffer(GL_FRAMEBUFFER, m_screenFbo);
}

void OpenGlRenderer::loadEffectConfig(String const& name, Json const& effectConfig, StringMap<String> const& shaders) {
  setMobileStartupStatus(strf("Renderer: compiling {} shader program...", name));
  if (auto effect = m_effects.ptr(name)) {
    Logger::info("Reloading OpenGL effect {}", name);
    glDeleteProgram(effect->program);
    m_effects.erase(name);
  }

  GLint status = 0;
  char logBuffer[1024];

  auto compileShaderSource = [&](GLenum type, String const& sourceText, char const* shaderName) -> GLuint {
    String shaderSource = normalizeShaderSource(sourceText, type);
    char const* sourcePtr = shaderSource.utf8Ptr();
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &sourcePtr, NULL);
    glCompileShader(shader);
    glGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (!status) {
      glGetShaderInfoLog(shader, sizeof(logBuffer), NULL, logBuffer);
      glDeleteShader(shader);
      throw RendererException(strf("Failed to compile {} shader: {}\n", shaderName, logBuffer));
    }

    return shader;
  };

  auto compileShader = [&](GLenum type, String const& name) -> GLuint {
    auto const* source = shaders.ptr(name);
    if (!source)
      return 0;
    return compileShaderSource(type, *source, name.utf8Ptr());
  };

  GLuint vertexShader = 0, fragmentShader = 0;
  try {
    vertexShader = compileShader(GL_VERTEX_SHADER, "vertex");
    fragmentShader = compileShader(GL_FRAGMENT_SHADER, "fragment");
  }
  catch (RendererException const& e) {
    Logger::error("Shader compile error, using default: {}", e.what());
    if (vertexShader) glDeleteShader(vertexShader);
    if (fragmentShader) glDeleteShader(fragmentShader);
    vertexShader = compileShaderSource(GL_VERTEX_SHADER, DefaultVertexShader, "default-vertex");
    fragmentShader = compileShaderSource(GL_FRAGMENT_SHADER, DefaultFragmentShader, "default-fragment");
  }

  GLuint program = glCreateProgram();

  if (vertexShader)
    glAttachShader(program, vertexShader);
  if (fragmentShader)
    glAttachShader(program, fragmentShader);
  glLinkProgram(program);

  if (vertexShader)
    glDeleteShader(vertexShader);
  if (fragmentShader)
    glDeleteShader(fragmentShader);

  glGetProgramiv(program, GL_LINK_STATUS, &status);
  if (!status) {
    glGetProgramInfoLog(program, sizeof(logBuffer), NULL, logBuffer);
    glDeleteProgram(program);
    throw RendererException(strf("Failed to link program: {}\n", logBuffer));
  }

  glUseProgram(m_program = program);

  auto& effect = m_effects.emplace(name, Effect()).first->second;
  effect.program = m_program;
  effect.config = effectConfig;
  effect.includeVBTextures = effectConfig.getBool("includeVBTextures",true);
  m_currentEffect = &effect;
  setupGlUniforms(effect, m_screenSize);

  for (auto const& p : effectConfig.getObject("effectParameters", {})) {
    EffectParameter effectParameter;

    effectParameter.parameterUniform = glGetUniformLocation(m_program, p.second.getString("uniform").utf8Ptr());
    if (effectParameter.parameterUniform == -1) {
      Logger::warn("OpenGL20 effect parameter '{}' in effect '{}' has no associated uniform, skipping", p.first, name);
    } else {
      String type = p.second.getString("type");
      if (type == "bool") {
        effectParameter.parameterType = RenderEffectParameter::typeIndexOf<bool>();
      } else if (type == "int") {
        effectParameter.parameterType = RenderEffectParameter::typeIndexOf<int>();
      } else if (type == "float") {
        effectParameter.parameterType = RenderEffectParameter::typeIndexOf<float>();
      } else if (type == "vec2") {
        effectParameter.parameterType = RenderEffectParameter::typeIndexOf<Vec2F>();
      } else if (type == "vec3") {
        effectParameter.parameterType = RenderEffectParameter::typeIndexOf<Vec3F>();
      } else if (type == "vec4") {
        effectParameter.parameterType = RenderEffectParameter::typeIndexOf<Vec4F>();
      } else {
        throw RendererException::format("Unrecognized effect parameter type '{}'", type);
      }

      if (p.second.getBool("scriptable",false)) {
        if (Json def = p.second.get("default", {})) {
          if (type == "bool") {
            effectParameter.parameterValue = (RenderEffectParameter)def.toBool();
          } else if (type == "int") {
            effectParameter.parameterValue = (RenderEffectParameter)(int)def.toInt();
          } else if (type == "float") {
            effectParameter.parameterValue = (RenderEffectParameter)def.toFloat();
          } else if (type == "vec2") {
            effectParameter.parameterValue = (RenderEffectParameter)jsonToVec2F(def);
          } else if (type == "vec3") {
            effectParameter.parameterValue = (RenderEffectParameter)jsonToVec3F(def);
          } else if (type == "vec4") {
            effectParameter.parameterValue = (RenderEffectParameter)jsonToVec4F(def);
          }
        }
        effect.scriptables[p.first] = effectParameter;
      } else {
        effect.parameters[p.first] = effectParameter;
        if (Json def = p.second.get("default", {})) {
          if (type == "bool") {
            setEffectParameter(p.first, def.toBool());
          } else if (type == "int") {
            setEffectParameter(p.first, (int)def.toInt());
          } else if (type == "float") {
            setEffectParameter(p.first, def.toFloat());
          } else if (type == "vec2") {
            setEffectParameter(p.first, jsonToVec2F(def));
          } else if (type == "vec3") {
            setEffectParameter(p.first, jsonToVec3F(def));
          } else if (type == "vec4") {
            setEffectParameter(p.first, jsonToVec4F(def));
          }
        }
      }
    }
  }

  // Assign each texture parameter a texture unit starting with MultiTextureCount, the first
  // few texture units are used by the primary textures being drawn.  Currently,
  // maximum texture units are not checked.
  unsigned parameterTextureUnit = effect.includeVBTextures ? MultiTextureCount : 0;

  for (auto const& p : effectConfig.getObject("effectTextures", {})) {
    EffectTexture effectTexture;
    effectTexture.textureUniform = glGetUniformLocation(m_program, p.second.getString("textureUniform").utf8Ptr());
    if (effectTexture.textureUniform == -1) {
      Logger::warn("OpenGL20 effect parameter '{}' has no associated uniform, skipping", p.first);
    } else {
        effectTexture.textureUnit = parameterTextureUnit++;
        glUniform1i(effectTexture.textureUniform, effectTexture.textureUnit);

        effectTexture.textureAddressing = TextureAddressingNames.getLeft(p.second.getString("textureAddressing", "clamp"));
        effectTexture.textureFiltering = TextureFilteringNames.getLeft(p.second.getString("textureFiltering", "nearest"));
        if (auto tsu = p.second.optString("textureSizeUniform")) {
          effectTexture.textureSizeUniform = glGetUniformLocation(m_program, tsu->utf8Ptr());
          if (effectTexture.textureSizeUniform == -1)
            Logger::warn("OpenGL20 effect parameter '{}' has textureSizeUniform '{}' with no associated uniform", p.first, *tsu);
        }

      effect.textures[p.first] = effectTexture;
    }
  }
  
  if (auto outFrameBufferId = effect.config.optString("frameBuffer")) {
    if (auto blitFrameBufferId = effect.config.optString("blitFrameBuffer")) {
      if ((*outFrameBufferId).equals((*blitFrameBufferId))) {
        effect.doubleBuffered = true;
      }
    }
    if (!effect.doubleBuffered) {
      if (auto fbts = effect.config.optArray("frameBufferTextures")) {
        for (auto const& fbt : *fbts) {
          if (auto inFrameBufferId = fbt.optString("framebuffer")) {
            if ((*outFrameBufferId).equals((*inFrameBufferId))) {
              effect.doubleBuffered = true;
              break;
            }
          }
        }
      }
    }
  }

  if (DebugEnabled)
    logGlErrorSummary("OpenGL errors setting effect config");
}

void OpenGlRenderer::setEffectParameter(String const& parameterName, RenderEffectParameter const& value) {
  auto ptr = m_currentEffect->parameters.ptr(parameterName);
  if (!ptr || (ptr->parameterValue && *ptr->parameterValue == value))
    return;

  if (ptr->parameterType != value.typeIndex())
    throw RendererException::format("OpenGlRenderer::setEffectParameter '{}' parameter type mismatch", parameterName);

  flushImmediatePrimitives();

  if (auto v = value.ptr<bool>())
    glUniform1i(ptr->parameterUniform, *v);
  else if (auto v = value.ptr<int>())
    glUniform1i(ptr->parameterUniform, *v);
  else if (auto v = value.ptr<float>())
    glUniform1f(ptr->parameterUniform, *v);
  else if (auto v = value.ptr<Vec2F>())
    glUniform2f(ptr->parameterUniform, (*v)[0], (*v)[1]);
  else if (auto v = value.ptr<Vec3F>())
    glUniform3f(ptr->parameterUniform, (*v)[0], (*v)[1], (*v)[2]);
  else if (auto v = value.ptr<Vec4F>())
    glUniform4f(ptr->parameterUniform, (*v)[0], (*v)[1], (*v)[2], (*v)[3]);

  ptr->parameterValue = value;
}

void OpenGlRenderer::setEffectScriptableParameter(String const& effectName, String const& parameterName, RenderEffectParameter const& value) {
  auto find = m_effects.find(effectName);
  if (find == m_effects.end())
    return;

  Effect& effect = find->second;
  
  auto ptr = effect.scriptables.ptr(parameterName);
  if (!ptr || (ptr->parameterValue && *ptr->parameterValue == value))
    return;

  if (ptr->parameterType != value.typeIndex())
    throw RendererException::format("OpenGlRenderer::setEffectScriptableParameter '{}' parameter type mismatch", parameterName);

  ptr->parameterValue = value;
}

Maybe<RenderEffectParameter> OpenGlRenderer::getEffectScriptableParameter(String const& effectName, String const& parameterName) {
  auto find = m_effects.find(effectName);
  if (find == m_effects.end())
    return {};

  Effect& effect = find->second;

  auto ptr = effect.scriptables.ptr(parameterName);
  if (!ptr)
    return {};
  
  return ptr->parameterValue;
}
Maybe<VariantTypeIndex> OpenGlRenderer::getEffectScriptableParameterType(String const& effectName, String const& parameterName) {
  auto find = m_effects.find(effectName);
  if (find == m_effects.end())
    return {};

  Effect& effect = find->second;

  auto ptr = effect.scriptables.ptr(parameterName);
  if (!ptr)
    return {};
  
  return ptr->parameterType;
}

void OpenGlRenderer::setEffectTexture(String const& textureName, ImageView const& image) {
  auto ptr = m_currentEffect->textures.ptr(textureName);
  if (!ptr)
    return;

  flushImmediatePrimitives();

  if (!ptr->textureValue || ptr->textureValue->textureId == 0) {
    ptr->textureValue = createGlTexture(image, ptr->textureAddressing, ptr->textureFiltering);
    ptr->textureValue->storedPixelFormat = image.format;
  } else {
    bool sameStorage = ptr->textureValue->textureSize == image.size
        && ptr->textureValue->storedPixelFormat == image.format;
    glBindTexture(GL_TEXTURE_2D, ptr->textureValue->textureId);
    ptr->textureValue->textureSize = image.size;
    ptr->textureValue->storedPixelFormat = image.format;
    ptr->textureValue->textureFiltering = ptr->textureFiltering;
    setTextureFiltering(ptr->textureValue->textureFiltering);
    uploadTextureImage(image.format, image.size, image.data, ptr->textureFiltering, sameStorage);

    size_t newBytes = (size_t)image.size[0] * image.size[1] * Star::bytesPerPixel(image.format);
    memoryAccountAdd(MemoryCategory::TextureAtlas, (int64_t)newBytes - (int64_t)ptr->textureValue->textureBytes);
    ptr->textureValue->textureBytes = newBytes;
  }

  if (ptr->textureSizeUniform != -1) {
    auto textureSize = ptr->textureValue->glTextureSize();
    glUniform2f(ptr->textureSizeUniform, textureSize[0], textureSize[1]);
  }
}

bool OpenGlRenderer::switchEffectConfig(String const& name) {
  flushImmediatePrimitives();
  auto find = m_effects.find(name);
  if (find == m_effects.end())
    return false;

  Effect& effect = find->second;
  if (m_currentEffect == &effect)
    return true;

  auto effectScreenSize = m_screenSize;
  Maybe<String> outFrameBufferId = effect.config.optString("frameBuffer");
  Maybe<String> effectFrameBuffer = effect.config.optString("frameBuffer");
  // Bypassed framebuffers render directly to the screen: when nothing will
  // ever sample the intermediate (no post-process layers), the FB indirection
  // costs a fullscreen blit + clear + render-target switch per frame for
  // nothing -- significant on translated drivers and mobile tilers alike.
  if (effectFrameBuffer && m_frameBufferBypass.contains(*effectFrameBuffer))
    effectFrameBuffer = {};
  if (auto frameBufferId = effectFrameBuffer) {
    auto buf = getGlFrameBuffer(*frameBufferId);
    if (effect.doubleBuffered) {
      if (!buf->hasAlt)
        buf->makeAlt(m_screenSize);
      buf->swap();
    }
    switchGlFrameBuffer(buf);
    // Shader screenSize stays the LOGICAL size (vertices are authored in full screen
    // pixels) so the world maps to the full NDC range; only the physical viewport
    // shrinks by sizeMul, so the same view rasterizes into fewer pixels and is then
    // upscaled on blit -- a fill-rate win with the field of view preserved.
    effectScreenSize = m_screenSize / (buf->sizeDiv);
    Vec2U fbViewport = buf->texture->textureSize;
    // Intermediate FBOs are canvas-sized with no screen offset; the offset
    // only applies to the final blit onto the physical screen FBO.
    glViewport(0, 0, fbViewport[0], fbViewport[1]);
  } else {
    m_currentFrameBuffer.reset();
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_screenFbo);
    // Restore the screen viewport (canvas positioned at its safe-area offset).
    glViewport(m_screenOffset[0], m_screenOffset[1], m_screenViewportSize[0], m_screenViewportSize[1]);
  }

  glUseProgram(m_program = effect.program);
  setupGlUniforms(effect, effectScreenSize);
  m_currentEffect = &effect;

  setEffectParameter("vertexRounding", m_multiSampling > 0);
  if (auto fbts = effect.config.optArray("frameBufferTextures")) {
    for (auto const& fbt : *fbts) {
      if (auto frameBufferId = fbt.optString("framebuffer")) {
        auto textureUniform = fbt.getString("texture");
        auto ptr = m_currentEffect->textures.ptr(textureUniform);
        if (ptr) {
          auto undefined = !ptr->textureValue || ptr->textureValue->textureId == 0;
          auto swapped = effect.doubleBuffered && outFrameBufferId && (*frameBufferId).equals(*outFrameBufferId);
          auto buf = getGlFrameBuffer(*frameBufferId);
          if (undefined || buf->hasAlt) {
            auto texture = swapped ? buf->altTexture : buf->texture;
            ptr->textureValue = texture;
            if (ptr->textureSizeUniform != -1 && undefined) {
              auto textureSize = ptr->textureValue->glTextureSize();
              glUniform2f(ptr->textureSizeUniform, textureSize[0], textureSize[1]);
            }
          }
        }
      }
    }
  }
  
  if (auto blitFrameBufferId = effect.config.optString("blitFrameBuffer")) {
    if (!m_frameBufferBypass.contains(*blitFrameBufferId))
      blitGlFrameBuffer(getGlFrameBuffer(*blitFrameBufferId), effect.doubleBuffered);
  }
  
  return true;
}

void OpenGlRenderer::setFrameBufferBypass(String const& id, bool bypass) {
  if (bypass)
    m_frameBufferBypass.add(id);
  else
    m_frameBufferBypass.remove(id);
}

bool OpenGlRenderer::switchFrameBuffer(String const& id) {
  if (m_frameBufferBypass.contains(id))
    return false;
  auto ptr = m_frameBuffers.ptr(id);
  if (!ptr)
    return false;
  if (m_currentFrameBuffer == *ptr)
    return true;
  flushImmediatePrimitives();
  switchGlFrameBuffer(*ptr);
  // Same viewport rule as switchEffectConfig's framebuffer path: the shader
  // screenSize uniform keeps the LOGICAL size (vertices are authored in full
  // screen pixels), only the physical viewport shrinks by sizeDiv/sizeMul, so
  // the same view rasterizes into fewer pixels.
  Vec2U fbViewport = (*ptr)->texture->textureSize;
  glViewport(0, 0, fbViewport[0], fbViewport[1]);
  return true;
}

void OpenGlRenderer::blitFrameBufferToCurrent(String const& id) {
  auto ptr = m_frameBuffers.ptr(id);
  if (!ptr)
    return;
  if (!m_currentFrameBuffer) {
    // Current target is the screen (e.g. when the usual intermediate is
    // bypassed): stretch-blit onto the physical screen viewport.
    flushImmediatePrimitives();
    Vec2U srcSize = (*ptr)->texture->textureSize;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, (*ptr)->id);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_screenFbo);
    glBlitFramebuffer(0, 0, srcSize[0], srcSize[1],
        m_screenOffset[0], m_screenOffset[1],
        m_screenOffset[0] + m_screenViewportSize[0], m_screenOffset[1] + m_screenViewportSize[1],
        GL_COLOR_BUFFER_BIT, srcSize == m_screenViewportSize ? GL_NEAREST : GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, m_screenFbo);
    return;
  }
  flushImmediatePrimitives();
  Vec2U srcSize = (*ptr)->texture->textureSize;
  Vec2U dstSize = m_currentFrameBuffer->texture->textureSize;
  glBindFramebuffer(GL_READ_FRAMEBUFFER, (*ptr)->id);
  glBlitFramebuffer(
    0, 0, srcSize[0], srcSize[1],
    0, 0, dstSize[0], dstSize[1],
    GL_COLOR_BUFFER_BIT, srcSize == dstSize ? GL_NEAREST : GL_LINEAR
  );
}

void OpenGlRenderer::compositeFrameBufferToCurrent(String const& id) {
  auto ptr = m_frameBuffers.ptr(id);
  if (!ptr)
    return;
  flushImmediatePrimitives();
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  render(renderTexturedRect(TexturePtr((*ptr)->texture), RectF::withSize({}, Vec2F(m_screenSize))));
  flushImmediatePrimitives();
  if (m_currentFrameBuffer && m_currentFrameBuffer->premultiplied)
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  else
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

void OpenGlRenderer::clearCurrentFrameBuffer() {
  flushImmediatePrimitives();
  if (m_scissorRect)
    glDisable(GL_SCISSOR_TEST);
  glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
  glClear(GL_COLOR_BUFFER_BIT);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
  if (m_scissorRect)
    glEnable(GL_SCISSOR_TEST);
}

void OpenGlRenderer::switchToDefaultFrameBuffer() {
  flushImmediatePrimitives();
  m_currentFrameBuffer.reset();
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_screenFbo);
  glViewport(m_screenOffset[0], m_screenOffset[1], m_screenViewportSize[0], m_screenViewportSize[1]);
  glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

void OpenGlRenderer::setScissorRect(Maybe<RectI> const& scissorRect) {
  if (m_recording) {
    // Recording keeps exact per-scissor segments (Switch HUD replay).
    if (scissorRect == m_logicalScissorRect && scissorRect == m_scissorRect)
      return;
    flushImmediatePrimitives();
    m_recordingSegments.append(RecordedSegment{scissorRect, {}});
    m_logicalScissorRect = scissorRect;
    m_scissorGroups.clear();
    applyGlScissor(scissorRect);
    return;
  }

  if (scissorRect == m_logicalScissorRect)
    return;
  m_logicalScissorRect = scissorRect;
  // Start a new group for primitives submitted from here on; an empty
  // trailing group just takes the new scissor.
  if (!m_scissorGroups.empty() && m_scissorGroups.last().start == m_immediatePrimitives.size())
    m_scissorGroups.last().scissor = scissorRect;
  else
    m_scissorGroups.append(ScissorGroup{m_immediatePrimitives.size(), scissorRect});
}

void OpenGlRenderer::applyGlScissor(Maybe<RectI> const& scissorRect) {
  if (scissorRect == m_scissorRect)
    return;

  m_scissorRect = scissorRect;
  if (m_scissorRect) {
    glEnable(GL_SCISSOR_TEST);
    float xScale = m_screenSize[0] ? (float)m_screenViewportSize[0] / (float)m_screenSize[0] : 1.0f;
    float yScale = m_screenSize[1] ? (float)m_screenViewportSize[1] / (float)m_screenSize[1] : 1.0f;
    glScissor(
      (GLint)std::round(m_scissorRect->xMin() * xScale) + (GLint)m_screenOffset[0],
      (GLint)std::round(m_scissorRect->yMin() * yScale) + (GLint)m_screenOffset[1],
      (GLsizei)std::round(m_scissorRect->width() * xScale),
      (GLsizei)std::round(m_scissorRect->height() * yScale)
    );
  } else {
    glDisable(GL_SCISSOR_TEST);
  }
}

bool OpenGlRenderer::primitivesWithin(size_t begin, size_t end, RectI const& rect) const {
  float xMin = rect.xMin(), yMin = rect.yMin(), xMax = rect.xMax(), yMax = rect.yMax();
  auto inside = [&](RenderVertex const& v) {
    return v.screenCoordinate[0] >= xMin && v.screenCoordinate[0] <= xMax
        && v.screenCoordinate[1] >= yMin && v.screenCoordinate[1] <= yMax;
  };
  for (size_t i = begin; i < end; ++i) {
    bool ok = m_immediatePrimitives[i].call([&](auto const& primitive) {
      using T = std::decay_t<decltype(primitive)>;
      if constexpr (std::is_same<T, RenderTriangle>::value)
        return inside(primitive.a) && inside(primitive.b) && inside(primitive.c);
      else if constexpr (std::is_same<T, RenderQuad>::value)
        return inside(primitive.a) && inside(primitive.b) && inside(primitive.c) && inside(primitive.d);
      else {
        for (auto const& v : primitive.vertexes) {
          if (!inside(v))
            return false;
        }
        return true;
      }
    });
    if (!ok)
      return false;
  }
  return true;
}

TexturePtr OpenGlRenderer::createTexture(Image const& texture, TextureAddressing addressing, TextureFiltering filtering) {
  return createGlTexture(texture, addressing, filtering);
}

void OpenGlRenderer::setSizeLimitEnabled(bool enabled) {
  m_limitTextureGroupSize = enabled;
}

void OpenGlRenderer::setMultiTexturingEnabled(bool enabled) {
  m_useMultiTexturing = enabled;
}

void OpenGlRenderer::setMultiSampling(unsigned multiSampling) {
  if (m_multiSampling == multiSampling)
    return;

  m_multiSampling = multiSampling;
  if (m_multiSampling) {
    glEnable(GL_MULTISAMPLE);
#if !defined(STAR_SYSTEM_IOS)
    glEnable(GL_SAMPLE_SHADING);
    glMinSampleShading(1.f);
#endif
  } else {
#if !defined(STAR_SYSTEM_IOS)
    glMinSampleShading(0.f);
    glDisable(GL_SAMPLE_SHADING);
#endif
    glDisable(GL_MULTISAMPLE);
  }
  loadConfig(m_config);
}

void OpenGlRenderer::setMainHDR(bool enabled) {
  if (m_hdrSetting == enabled)
    return;
  
  m_hdrSetting = enabled;
  loadConfig(m_config);
}

TextureGroupPtr OpenGlRenderer::createTextureGroup(TextureGroupSize textureSize, TextureFiltering filtering) {
  int maxTextureSize;
  glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTextureSize);
  maxTextureSize = min(maxTextureSize, (2 << 14));
  // Large texture sizes are not always supported
  if (textureSize == TextureGroupSize::Large && (m_limitTextureGroupSize || maxTextureSize < 4096))
    textureSize = TextureGroupSize::Medium;

  unsigned atlasNumCells;
  if (textureSize == TextureGroupSize::Large)
    atlasNumCells = 256;
  else if (textureSize == TextureGroupSize::Medium)
    atlasNumCells = 128;
  else // TextureGroupSize::Small
    atlasNumCells = 64;

  Logger::info("detected supported OpenGL texture size {}, using atlasNumCells {}", maxTextureSize, atlasNumCells);

  auto glTextureGroup = make_shared<GlTextureGroup>(atlasNumCells);
  glTextureGroup->textureAtlasSet.textureFiltering = filtering;
  m_liveTextureGroups.append(glTextureGroup);
  return glTextureGroup;
}

RenderBufferPtr OpenGlRenderer::createRenderBuffer() {
  return createGlRenderBuffer();
}

List<RenderPrimitive>& OpenGlRenderer::immediatePrimitives() {
  return m_immediatePrimitives;
}

void OpenGlRenderer::render(RenderPrimitive primitive) {
  m_immediatePrimitives.append(std::move(primitive));
}

void OpenGlRenderer::renderBuffer(RenderBufferPtr const& renderBuffer, Mat3F const& transformation) {
  flushImmediatePrimitives();
  renderGlBuffer(*convert<GlRenderBuffer>(renderBuffer.get()), transformation);
}

void OpenGlRenderer::flush(Mat3F const& transformation) {
  flushImmediatePrimitives(transformation);
}

void OpenGlRenderer::setScreenSize(Vec2U screenSize) {
  m_screenSize = screenSize;
  if (!m_screenViewportExplicit || m_screenViewportSize[0] == 0 || m_screenViewportSize[1] == 0)
    m_screenViewportSize = screenSize;
  glViewport(m_screenOffset[0], m_screenOffset[1], m_screenViewportSize[0], m_screenViewportSize[1]);
  glUniform2f(m_screenSizeUniform, m_screenSize[0], m_screenSize[1]);

  for (auto& frameBuffer : m_frameBuffers) {
    if (frameBuffer.second->overrideSize) {
      continue; // don't resize this one
    }
    unsigned sizeDiv = frameBuffer.second->sizeDiv;
    Vec2U textureSize = framebufferTextureSize(m_screenSize, sizeDiv, frameBuffer.second->sizeMul);
    bool hdr = settingModeValue(frameBuffer.second->hdrMode,m_hdrSetting) && supportsHdrFramebuffers();
    if (unsigned multisample = frameBuffer.second->multisample) {
      auto internalFormat =  hdr ? GL_RGBA16F : GL_RGBA8;
      
      glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, frameBuffer.second->texture->glTextureId());
      glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, multisample, internalFormat, textureSize[0], textureSize[1], GL_TRUE);
      if (frameBuffer.second->hasAlt) {
        glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, frameBuffer.second->altTexture->glTextureId());
        glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, multisample, internalFormat, textureSize[0], textureSize[1], GL_TRUE);
      }
    } else {
      auto format = frameBuffer.second->alpha ? GL_RGBA : GL_RGB;
      auto internalFormat =  hdr ? 
          (frameBuffer.second->alpha ? GL_RGBA16F : GL_RGB16F) :
          (frameBuffer.second->alpha ? GL_RGBA8 : GL_RGB8);
      auto type = hdr ? GL_FLOAT : GL_UNSIGNED_BYTE;
      
      glBindTexture(GL_TEXTURE_2D, frameBuffer.second->texture->glTextureId());
      glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, textureSize[0], textureSize[1], 0, format, type, NULL);
      if (frameBuffer.second->hasAlt) {
        glBindTexture(GL_TEXTURE_2D, frameBuffer.second->altTexture->glTextureId());
        glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, textureSize[0], textureSize[1], 0, format, type, NULL);
      }
    }
    frameBuffer.second->texture->textureSize = textureSize;
    if (frameBuffer.second->hasAlt)
      frameBuffer.second->altTexture->textureSize = textureSize;
  }
}

void OpenGlRenderer::setScreenViewportSize(Vec2U viewportSize) {
  m_screenViewportSize = viewportSize;
  m_screenViewportExplicit = true;
  glViewport(m_screenOffset[0], m_screenOffset[1], m_screenViewportSize[0], m_screenViewportSize[1]);
}

void OpenGlRenderer::startFrame() {
#ifdef STAR_SYSTEM_SWITCH
  // GPU frame-time attribution: an EXT_disjoint_timer_query spanning
  // startFrame..finishFrame. CPU-side laps cannot distinguish "GPU is busy"
  // from vsync/present echo in the pacing-fence wait; this can.
  if (m_gpuTimerState == 0) {
    auto exts = (char const*)glGetString(GL_EXTENSIONS);
    m_gpuTimerState = (exts && strstr(exts, "GL_EXT_disjoint_timer_query")) ? 1 : -1;
    if (m_gpuTimerState == 1)
      glGenQueries(3, m_gpuTimerQueries);
    Logger::info("[perf-gl] GPU timer queries {}", m_gpuTimerState == 1 ? "enabled" : "unsupported");
  }
  if (m_gpuTimerState == 1) {
    if (m_gpuTimerPending[m_gpuTimerIndex]) {
      GLuint available = 0;
      glGetQueryObjectuiv(m_gpuTimerQueries[m_gpuTimerIndex], GL_QUERY_RESULT_AVAILABLE, &available);
      if (available) {
        GLuint elapsedNs = 0;
        glGetQueryObjectuiv(m_gpuTimerQueries[m_gpuTimerIndex], GL_QUERY_RESULT, &elapsedNs);
        g_glGpuNs.fetch_add(elapsedNs, std::memory_order_relaxed);
        g_glGpuSamples.fetch_add(1, std::memory_order_relaxed);
        m_gpuTimerPending[m_gpuTimerIndex] = false;
      }
    }
    if (!m_gpuTimerPending[m_gpuTimerIndex]) {
      glBeginQuery(GL_TIME_ELAPSED_EXT, m_gpuTimerQueries[m_gpuTimerIndex]);
      m_gpuTimerBegun = true;
    }
  }
#endif
  if (m_scissorRect)
    glDisable(GL_SCISSOR_TEST);

  glViewport(m_screenOffset[0], m_screenOffset[1], m_screenViewportSize[0], m_screenViewportSize[1]);

  for (auto& frameBuffer : m_frameBuffers) {
    if (!frameBuffer.second->preserve && !m_frameBufferBypass.contains(frameBuffer.first)) {
      glBindFramebuffer(GL_DRAW_FRAMEBUFFER, frameBuffer.second->id);
      if (frameBuffer.second->clear)
        glClear(GL_COLOR_BUFFER_BIT);
      
      if (frameBuffer.second->hasAlt) {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, frameBuffer.second->altId);
        if (frameBuffer.second->clear)
          glClear(GL_COLOR_BUFFER_BIT);
      }
      
    }
    frameBuffer.second->blitted = false;
  }

  glBindFramebuffer(GL_FRAMEBUFFER, m_screenFbo);

  // One-shot: when the caller guarantees every screen pixel will be written
  // this frame (world render + background blit cover the full viewport), the
  // clear is redundant fill.  The flag re-arms every frame, so any path that
  // does not explicitly skip (title screens, menus) always clears.
  //
  // The guarantee only holds when the VIEWPORT covers the whole surface: on
  // iOS the viewport is inset by the safe area, and skipping the clear lets
  // anything rasterized into the margins (the ImGui touch overlay renders
  // with a full-window clip) persist forever -- dragging the joystick into
  // the notch bar literally finger-painted permanent smears there.
  bool viewportCoversSurface = m_screenOffset == Vec2U(0, 0)
      && (m_windowSurfaceSize == Vec2U(0, 0) || m_windowSurfaceSize == m_screenViewportSize);
  if (!(m_skipNextScreenClear && viewportCoversSurface))
    glClear(GL_COLOR_BUFFER_BIT);
  m_skipNextScreenClear = false;

  if (m_scissorRect)
    glEnable(GL_SCISSOR_TEST);
}

void OpenGlRenderer::skipNextScreenClear() {
  m_skipNextScreenClear = true;
}

void OpenGlRenderer::finishFrame() {
  flushImmediatePrimitives();
#ifdef STAR_SYSTEM_SWITCH
  if (m_gpuTimerBegun) {
    glEndQuery(GL_TIME_ELAPSED_EXT);
    m_gpuTimerPending[m_gpuTimerIndex] = true;
    m_gpuTimerIndex = (m_gpuTimerIndex + 1) % 3;
    m_gpuTimerBegun = false;
  }
#endif

#ifdef STAR_SYSTEM_FAMILY_MOBILE
  // Explicit frame pacing: cap GPU work in flight at two frames.  With the
  // swap interval at 0 (Switch) or driver-dependent present pacing (mobile),
  // nothing else bounds the queue -- if the GPU momentarily falls behind the
  // submit rate, in-flight work accumulates without limit, every implicit
  // sync (e.g. glBufferSubData into a busy buffer) waits on ever-older work,
  // and the frame time degrades monotonically without ever recovering.  A
  // bounded queue keeps those waits small and makes recovery automatic; the
  // wait, when needed, lands here where it is measured (finish lap) instead
  // of at arbitrary sync points mid-frame.
  {
    // NOTE: the fence ring lives in renderer MEMBERS, not function statics --
    // statics would survive a return-to-launcher + relaunch and dangle into
    // the destroyed GL context (first wait of the new session would fault).
    // Bisect lever (Switch only): drop nofence.flag on the sd card (checked
    // once at startup) to disable the pacing-fence ring entirely.
#ifdef STAR_SYSTEM_SWITCH
    static int s_fencesEnabled = -1;
    if (s_fencesEnabled < 0) {
      struct stat st;
      s_fencesEnabled = (stat("/switch/oSBM/nofence.flag", &st) == 0) ? 0 : 1;
    }
#else
    constexpr int s_fencesEnabled = 1;
#endif
    if (s_fencesEnabled && m_frameFences[m_fenceIndex]) {
      glClientWaitSync(m_frameFences[m_fenceIndex], GL_SYNC_FLUSH_COMMANDS_BIT, 100000000ull); // 100ms cap
      glDeleteSync(m_frameFences[m_fenceIndex]);
      m_frameFences[m_fenceIndex] = nullptr;
    }
    if (s_fencesEnabled) {
      m_frameFences[m_fenceIndex] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
      m_fenceIndex = (m_fenceIndex + 1) % 2;
    }
  }
#endif

#ifdef STAR_SYSTEM_SWITCH
  {
    static int64_t s_glFrames = 0;
    if (++s_glFrames >= 150) {
      int64_t gpuSamples = std::max<int64_t>(g_glGpuSamples.load(), 1);
      Logger::info("[perf-gl] draws={}/f texBinds={}/f vbReuse={}/f vbRealloc={}/f texNew={} texDel={} vbUpKB={}/f texUpKB={}/f gpu={:.1f}ms",
          g_glDrawCalls.load() / s_glFrames, g_glTextureBinds.load() / s_glFrames,
          g_glBufferReuses.load() / s_glFrames, g_glBufferReallocs.load() / s_glFrames,
          g_glTextureNews.load(), g_glTextureDels.load(),
          g_glBufferUploadBytes.load() / 1024 / s_glFrames,
          g_glTexUploadBytes.load() / 1024 / s_glFrames,
          g_glGpuNs.load() / 1e6 / gpuSamples);
      g_glDrawCalls = 0;
      g_glTextureBinds = 0;
      g_glBufferReuses = 0;
      g_glBufferReallocs = 0;
      g_glTextureNews = 0;
      g_glTextureDels = 0;
      g_glBufferUploadBytes = 0;
      g_glTexUploadBytes = 0;
      g_glGpuNs = 0;
      g_glGpuSamples = 0;
      s_glFrames = 0;
    }
  }
#endif

#ifdef STAR_SYSTEM_SWITCH
  // Diagnostic self-screenshot of the fully composed frame (world + HUD):
  // host-side captures of the emulator window can be black under Wayland
  // direct scanout, so this is the reliable way to verify visual output.
  // Ryujinx's glReadPixels row pitch is buggy (only ~width/4 of each row is
  // valid) but colors and shapes remain judgeable.
  {
    // Poll via the CONTENT of an always-existing control file: checking for
    // a missing file on Switch means opendir+readdir (libnx stat aborts on
    // missing paths), and libnx fsdev path handling races other threads'
    // file IO -- an opendir poll here intermittently crashed in strchr.
    // Reading an existing file with fopen is safe. Trigger externally with:
    //   echo 1 > /switch/oSBM/screenshot.ctl
    static uint64_t s_ssCheckCounter = 0;
    static int s_ssCtlState = -1; // -1 unchecked, 0 ready, 1 unavailable
    if (s_ssCtlState == -1 && ++s_ssCheckCounter >= 300) {
      // One-time setup, done well after boot so the SD devoptab is stable:
      // ensure the control file exists (single opendir-based existence check).
      s_ssCtlState = 1;
      try {
        if (!File::isFile("/switch/oSBM/screenshot.ctl"))
          File::writeFile("0", 1, "/switch/oSBM/screenshot.ctl");
        s_ssCtlState = 0;
      } catch (std::exception const&) {}
    }
    auto screenshotRequested = [&]() -> bool {
      if (s_ssCtlState != 0)
        return false;
      try {
        auto contents = File::readFile("/switch/oSBM/screenshot.ctl");
        if (!contents.empty() && contents[0] == '1') {
          File::writeFile("0", 1, "/switch/oSBM/screenshot.ctl");
          return true;
        }
      } catch (std::exception const&) {}
      return false;
    };
    if (s_ssCtlState == 0 && s_ssCheckCounter++ % 60 == 0 && screenshotRequested()) {
      Vec2U wsize = m_screenSize;
      Image img(wsize, PixelFormat::RGBA32);
      glBindFramebuffer(GL_READ_FRAMEBUFFER, m_screenFbo);
      glPixelStorei(GL_PACK_ALIGNMENT, 1);
      glReadPixels(0, 0, wsize[0], wsize[1], GL_RGBA, GL_UNSIGNED_BYTE, img.data());
      try {
        img.writePng(File::open("/switch/oSBM/screenshot.png", IOMode::Write));
        // Also dump the named intermediate framebuffers, to localize which
        // stage lost its content if the composed frame looks wrong.
        for (auto const& fbName : {String("main"), String("hud"), String("background")}) {
          if (auto fb = m_frameBuffers.ptr(fbName)) {
            Vec2U fbSize = framebufferTextureSize(m_screenSize, (*fb)->sizeDiv, (*fb)->sizeMul);
            Image fbImg(fbSize, PixelFormat::RGBA32);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, (*fb)->id);
            glReadPixels(0, 0, fbSize[0], fbSize[1], GL_RGBA, GL_UNSIGNED_BYTE, fbImg.data());
            fbImg.writePng(File::open(strf("/switch/oSBM/screenshot_{}.png", fbName), IOMode::Write));
          }
        }
        glBindFramebuffer(GL_READ_FRAMEBUFFER, m_screenFbo);
        Logger::info("Diagnostic screenshot written ({}x{})", wsize[0], wsize[1]);
      } catch (std::exception const& e) {
        Logger::error("Diagnostic screenshot failed: {}", e.what());
      }
    }
  }
#endif

  // Atlas compression is pure memory housekeeping (defragmenting atlas
  // pages), but each pass SCANS every texture in the group -- measured at
  // several ms/frame with a full world's sprite set loaded. Run it on a
  // fraction of frames; a few frames of defrag latency is invisible.
#ifdef STAR_SYSTEM_FAMILY_MOBILE
  static unsigned s_compressionCounter = 0;
  float memFrac = memoryUsageCached().fraction();
  bool underPressure = memFrac >= 0.70f;
  bool runCompression = underPressure || (++s_compressionCounter % 8) == 0;
#else
  bool runCompression = true;
#endif
  if (runCompression) {
    // Make sure that the immediate render buffer doesn't needlessly lock
    // textures from being compressed (only matters when compression runs).
    List<RenderPrimitive> empty;
    m_immediateRenderBuffer->set(empty);
    filter(m_liveTextureGroups, [&](auto const& p) {
          unsigned compressions = 1;
#ifdef STAR_SYSTEM_FAMILY_MOBILE
          if (memFrac >= 0.80f)
            compressions = 32;
          else if (underPressure)
            compressions = 8;
#endif

          if (!p.unique() || p->textureAtlasSet.totalTextures() > 0) {
            p->textureAtlasSet.compressionPass(compressions);
            return true;
          }

          return false;
        });
  }

  // Blit if another shader hasn't
  glBindFramebuffer(GL_FRAMEBUFFER, m_screenFbo);

  if (DebugEnabled)
    logGlErrorSummary("OpenGL errors this frame");
}

OpenGlRenderer::GlTextureAtlasSet::GlTextureAtlasSet(unsigned atlasNumCells)
  : TextureAtlasSet(16, atlasNumCells) {}

OpenGlRenderer::GlTextureAtlasSet::~GlTextureAtlasSet() {
  if (m_copyFbo != 0)
    glDeleteFramebuffers(1, &m_copyFbo);
  memoryAccountAdd(MemoryCategory::TextureAtlas, -(int64_t)m_atlasBytes);
}

GLuint OpenGlRenderer::GlTextureAtlasSet::createAtlasTexture(Vec2U const& size, PixelFormat pixelFormat) {
  GLuint glTextureId;
  glGenTextures(1, &glTextureId);
#ifdef STAR_SYSTEM_SWITCH
  g_glTextureNews.fetch_add(1, std::memory_order_relaxed);
#endif
  if (glTextureId == 0)
    throw RendererException("Could not generate texture in OpenGlRenderer::TextureGroup::createAtlasTexture()");

  glBindTexture(GL_TEXTURE_2D, glTextureId);

  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

  if (textureFiltering == TextureFiltering::Nearest) {
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  } else {
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  }

  uploadTextureImage(pixelFormat, size, nullptr, textureFiltering);

  // One atlas page is tens of megabytes (4096x4096 RGBA = 64MB) and on the
  // Switch the GL driver carves it out of the same heap as everything else,
  // so this is the single biggest line item the RAM indicator reports.
  unsigned bytes = size[0] * size[1] * Star::bytesPerPixel(pixelFormat);
  m_atlasBytes += bytes;
  memoryAccountAdd(MemoryCategory::TextureAtlas, (int64_t)bytes);

  return glTextureId;
}

void OpenGlRenderer::GlTextureAtlasSet::destroyAtlasTexture(GLuint const& glTexture) {
  glDeleteTextures(1, &glTexture);
#ifdef STAR_SYSTEM_SWITCH
  g_glTextureDels.fetch_add(1, std::memory_order_relaxed);
#endif

  Vec2U size = atlasTextureSize();
  unsigned bytes = size[0] * size[1] * Star::bytesPerPixel(PixelFormat::RGBA32);
  m_atlasBytes -= bytes;
  memoryAccountAdd(MemoryCategory::TextureAtlas, -(int64_t)bytes);
}

bool OpenGlRenderer::GlTextureAtlasSet::copyAtlasRegion(GLuint const& destTexture, Vec2U const& destBottomLeft,
    GLuint const& sourceTexture, RectU const& sourceRegion) {
  if (m_copyFbo == 0) {
    glGenFramebuffers(1, &m_copyFbo);
    if (m_copyFbo == 0)
      return false;
  }

  // Read/draw bindings are separate so this never disturbs whatever the
  // renderer is drawing into; only the read side is touched and restored.
  GLint previousReadFbo = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previousReadFbo);

  glBindFramebuffer(GL_READ_FRAMEBUFFER, m_copyFbo);
  glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, sourceTexture, 0);

  bool ok = glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  if (ok) {
    // Drain anything an earlier call left queued: the check below must report
    // on this copy alone, or one unrelated error disables compaction for good.
    while (glGetError() != GL_NO_ERROR) {}
    glBindTexture(GL_TEXTURE_2D, destTexture);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, destBottomLeft[0], destBottomLeft[1],
        sourceRegion.xMin(), sourceRegion.yMin(), sourceRegion.width(), sourceRegion.height());
    ok = glGetError() == GL_NO_ERROR;
  }

  glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, previousReadFbo);

  if (!ok)
    Logger::warn("Atlas compaction disabled: this GL driver cannot copy atlas-to-atlas");

  return ok;
}

void OpenGlRenderer::GlTextureAtlasSet::copyAtlasPixels(
    GLuint const& glTexture, Vec2U const& bottomLeft, Image const& image) {
  glBindTexture(GL_TEXTURE_2D, glTexture);

  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  GLenum format;
  auto pixelFormat = image.pixelFormat();
  if (pixelFormat == PixelFormat::RGB24)
    format = GL_RGB;
  else if (pixelFormat == PixelFormat::RGBA32)
    format = GL_RGBA;
  else if (pixelFormat == PixelFormat::BGR24)
    format = GL_BGR;
  else if (pixelFormat == PixelFormat::BGRA32)
    format = GL_BGRA;
  else
    throw RendererException("Unsupported texture format in OpenGlRenderer::TextureGroup::copyAtlasPixels");

  glTexSubImage2D(GL_TEXTURE_2D, 0, bottomLeft[0], bottomLeft[1], image.width(), image.height(), format, GL_UNSIGNED_BYTE, image.data());
#ifdef STAR_SYSTEM_SWITCH
  g_glTexUploadBytes.fetch_add((int64_t)image.width() * image.height() * image.bytesPerPixel(), std::memory_order_relaxed);
#endif
}

OpenGlRenderer::GlTextureGroup::GlTextureGroup(unsigned atlasNumCells)
  : textureAtlasSet(atlasNumCells) {}

OpenGlRenderer::GlTextureGroup::~GlTextureGroup() {
  textureAtlasSet.reset();
}

TextureFiltering OpenGlRenderer::GlTextureGroup::filtering() const {
  return textureAtlasSet.textureFiltering;
}

TexturePtr OpenGlRenderer::GlTextureGroup::create(Image const& texture) {
  // If the image is empty, or would not fit in the texture atlas with border
  // pixels, just create a regular texture
  Vec2U atlasTextureSize = textureAtlasSet.atlasTextureSize();
  if (texture.empty() || texture.width() + 2 > atlasTextureSize[0] || texture.height() + 2 > atlasTextureSize[1])
    return createGlTexture(texture, TextureAddressing::Clamp, textureAtlasSet.textureFiltering);

  auto glGroupedTexture = make_ref<GlGroupedTexture>();
  glGroupedTexture->parentGroup = shared_from_this();
  glGroupedTexture->parentAtlasTexture = textureAtlasSet.addTexture(texture);

  return glGroupedTexture;
}

OpenGlRenderer::GlGroupedTexture::~GlGroupedTexture() {
  if (parentAtlasTexture)
    parentGroup->textureAtlasSet.freeTexture(parentAtlasTexture);
}

Vec2U OpenGlRenderer::GlGroupedTexture::size() const {
  return parentAtlasTexture->imageSize();
}

TextureFiltering OpenGlRenderer::GlGroupedTexture::filtering() const {
  return parentGroup->filtering();
}

TextureAddressing OpenGlRenderer::GlGroupedTexture::addressing() const {
  return TextureAddressing::Clamp;
}

GLuint OpenGlRenderer::GlGroupedTexture::glTextureId() const {
  return parentAtlasTexture->atlasTexture();
}

Vec2U OpenGlRenderer::GlGroupedTexture::glTextureSize() const {
  return parentGroup->textureAtlasSet.atlasTextureSize();
}

Vec2U OpenGlRenderer::GlGroupedTexture::glTextureCoordinateOffset() const {
  return parentAtlasTexture->atlasTextureCoordinates().min();
}

void OpenGlRenderer::GlGroupedTexture::incrementBufferUseCount() {
  if (bufferUseCount == 0)
    parentAtlasTexture->setLocked(true);
  ++bufferUseCount;
}

void OpenGlRenderer::GlGroupedTexture::decrementBufferUseCount() {
  starAssert(bufferUseCount != 0);
  if (bufferUseCount == 1)
    parentAtlasTexture->setLocked(false);
  --bufferUseCount;
}

OpenGlRenderer::GlLoneTexture::~GlLoneTexture() {
  if (textureId != 0)
    glDeleteTextures(1, &textureId);
#ifdef STAR_SYSTEM_SWITCH
    g_glTextureDels.fetch_add(1, std::memory_order_relaxed);
#endif
  memoryAccountAdd(MemoryCategory::TextureAtlas, -(int64_t)textureBytes);
}

Vec2U OpenGlRenderer::GlLoneTexture::size() const {
  return textureSize;
}

TextureFiltering OpenGlRenderer::GlLoneTexture::filtering() const {
  return textureFiltering;
}

TextureAddressing OpenGlRenderer::GlLoneTexture::addressing() const {
  return textureAddressing;
}

GLuint OpenGlRenderer::GlLoneTexture::glTextureId() const {
  return textureId;
}

Vec2U OpenGlRenderer::GlLoneTexture::glTextureSize() const {
  return textureSize;
}

Vec2U OpenGlRenderer::GlLoneTexture::glTextureCoordinateOffset() const {
  return Vec2U();
}

// Render buffers churn constantly while the world scrolls (chunk/entity buffers are
// created and destroyed every frame), and per-frame glGen/glDelete/glBufferData cycles
// slowly fragment mobile-family driver heaps, degrading GL call latency over long
// sessions. Pooling the underlying GL objects across GlRenderBuffer lifetimes makes
// steady-state frames allocation-free. GL objects are only touched on the render
// thread (same invariant the previous direct glDelete calls relied on).
struct PooledGlVertexBuffer {
  GLuint id = 0;
  size_t byteCapacity = 0;
};
static List<PooledGlVertexBuffer> s_vertexBufferPool;
static List<GLuint> s_vertexArrayPool;
static size_t const VertexBufferPoolMax = 256;
static size_t const VertexArrayPoolMax = 128;

static PooledGlVertexBuffer acquirePooledVertexBuffer(size_t needed) {
  if (s_vertexBufferPool.empty())
    return {};
  // Best fit: smallest capacity that holds `needed`, else the largest (it will grow).
  size_t pick = 0;
  for (size_t i = 1; i < s_vertexBufferPool.size(); ++i) {
    auto const& c = s_vertexBufferPool[i];
    auto const& b = s_vertexBufferPool[pick];
    bool cFits = c.byteCapacity >= needed, bFits = b.byteCapacity >= needed;
    if (cFits ? (!bFits || c.byteCapacity < b.byteCapacity) : (!bFits && c.byteCapacity > b.byteCapacity))
      pick = i;
  }
  auto out = s_vertexBufferPool[pick];
  s_vertexBufferPool[pick] = s_vertexBufferPool.last();
  s_vertexBufferPool.removeLast();
  return out;
}

static void releasePooledVertexBuffer(PooledGlVertexBuffer vb) {
  if (s_vertexBufferPool.size() < VertexBufferPoolMax)
    s_vertexBufferPool.append(vb);
  else
    glDeleteBuffers(1, &vb.id);
}

static GLuint acquirePooledVertexArray() {
  if (!s_vertexArrayPool.empty())
    return s_vertexArrayPool.takeLast();
  GLuint id = 0;
  glGenVertexArrays(1, &id);
  return id;
}

static void releasePooledVertexArray(GLuint id) {
  if (s_vertexArrayPool.size() < VertexArrayPoolMax)
    s_vertexArrayPool.append(id);
  else
    glDeleteVertexArrays(1, &id);
}

void flushPooledGlObjects(bool deleteObjects) {
  if (deleteObjects) {
    for (auto const& vb : s_vertexBufferPool)
      glDeleteBuffers(1, &vb.id);
    for (auto id : s_vertexArrayPool)
      glDeleteVertexArrays(1, &id);
  }
  s_vertexBufferPool.clear();
  s_vertexArrayPool.clear();
}

OpenGlRenderer::GlRenderBuffer::GlRenderBuffer() {
  vertexArray = acquirePooledVertexArray();
}

OpenGlRenderer::GlRenderBuffer::~GlRenderBuffer() {
  for (auto const& texture : usedTextures) {
    if (auto gt = as<GlGroupedTexture>(texture.get()))
      gt->decrementBufferUseCount();
  }
  for (auto const& vb : vertexBuffers)
    releasePooledVertexBuffer({vb.vertexBuffer, vb.byteCapacity});
  releasePooledVertexArray(vertexArray);
}

void OpenGlRenderer::GlRenderBuffer::set(List<RenderPrimitive>& primitives) {
  for (auto const& texture : usedTextures) {
    if (auto gt = as<GlGroupedTexture>(texture.get()))
      gt->decrementBufferUseCount();
  }
  usedTextures.clear();

  auto oldVertexBuffers = take(vertexBuffers);

  List<GLuint> currentTextures;
  List<Vec2U> currentTextureSizes;
  size_t currentVertexCount = 0;
  glBindVertexArray(vertexArray);
  auto finishCurrentBuffer = [&]() {
    if (currentVertexCount > 0) {
      GlVertexBuffer vb;
      for (size_t i = 0; i < currentTextures.size(); ++i) {
        vb.textures.append(GlVertexBufferTexture{currentTextures[i], currentTextureSizes[i]});
      }
      vb.vertexCount = currentVertexCount;
      // Grow-only power-of-two buffer capacities: exact-size STREAM_DRAW respecification
      // fragments the driver heap over long sessions (GL calls slow down monotonically on
      // mobile-family drivers). Bucketing sizes means steady-state frames never reallocate.
      size_t needed = accumulationBuffer.size();
      size_t bucketed = 1024;
      while (bucketed < needed)
        bucketed <<= 1;
      if (!oldVertexBuffers.empty()) {
        auto oldVb = oldVertexBuffers.takeLast();
        vb.vertexBuffer = oldVb.vertexBuffer;
        vb.byteCapacity = oldVb.byteCapacity;
      } else {
        auto pooled = acquirePooledVertexBuffer(needed);
        if (!pooled.id)
          glGenBuffers(1, &pooled.id);
        vb.vertexBuffer = pooled.id;
        vb.byteCapacity = pooled.byteCapacity;
      }
      glBindBuffer(GL_ARRAY_BUFFER, vb.vertexBuffer);
      if (vb.byteCapacity >= needed) {
        glBufferSubData(GL_ARRAY_BUFFER, 0, needed, accumulationBuffer.ptr());
#ifdef STAR_SYSTEM_SWITCH
        g_glBufferReuses.fetch_add(1, std::memory_order_relaxed);
        g_glBufferUploadBytes.fetch_add(needed, std::memory_order_relaxed);
#endif
      } else {
        vb.byteCapacity = bucketed;
        glBufferData(GL_ARRAY_BUFFER, bucketed, nullptr, GL_STREAM_DRAW);
        glBufferSubData(GL_ARRAY_BUFFER, 0, needed, accumulationBuffer.ptr());
#ifdef STAR_SYSTEM_SWITCH
        g_glBufferReallocs.fetch_add(1, std::memory_order_relaxed);
        g_glBufferUploadBytes.fetch_add(needed, std::memory_order_relaxed);
#endif
      }

      vertexBuffers.emplace_back(std::move(vb));

      currentTextures.clear();
      currentTextureSizes.clear();
      accumulationBuffer.clear();
      currentVertexCount = 0;
    }
  };

  auto textureCount = useMultiTexturing ? MultiTextureCount : 1;
  auto addCurrentTexture = [&](TexturePtr texture) -> pair<uint8_t, Vec2F> {
    if (!texture)
      texture = whiteTexture;

    auto glTexture = as<GlTexture>(texture.get());
    GLuint glTextureId = glTexture->glTextureId();

    auto textureIndex = currentTextures.indexOf(glTextureId);
    if (textureIndex == NPos) {
      if (currentTextures.size() >= textureCount)
        finishCurrentBuffer();

      textureIndex = currentTextures.size();
      currentTextures.append(glTextureId);
      currentTextureSizes.append(glTexture->glTextureSize());
    }

    if (auto gt = as<GlGroupedTexture>(texture.get()))
      gt->incrementBufferUseCount();
    usedTextures.add(std::move(texture));

    return {float(textureIndex), Vec2F(glTexture->glTextureCoordinateOffset())};
  };

  auto appendBufferVertex = [&](RenderVertex const& v, uint8_t textureIndex, Vec2F textureCoordinateOffset, RenderVertex const& prev, RenderVertex const& next) {
    size_t off = accumulationBuffer.size();
    accumulationBuffer.resize(accumulationBuffer.size() + sizeof(GlRenderVertex));
    GlRenderVertex& glv = *(GlRenderVertex*)(accumulationBuffer.ptr() + off);
    glv.pos = v.screenCoordinate;
    glv.uv = v.textureCoordinate + textureCoordinateOffset;
    glv.color = v.color;
    glv.pack.vars.textureIndex = textureIndex;
    glv.pack.vars.fullbright = v.param1 > 0.0f;
    // Tell the vertex shader to round to the nearest pixel if the vertices form a straight
    // edge, to ensure sharpness with supersampling. If we rounded *all* vertex positions,
    // it'd cause slight visual issues with sprites rotating around a point.
    glv.pack.vars.rX = min(abs(glv.pos.x() - prev.screenCoordinate.x()), abs(glv.pos.x() - next.screenCoordinate.x())) < 0.001f;
    glv.pack.vars.rY = min(abs(glv.pos.y() - prev.screenCoordinate.y()), abs(glv.pos.y() - next.screenCoordinate.y())) < 0.001f;
    glv.pack.vars.unused = 0;
    ++currentVertexCount;
    return glv;
  };

  uint8_t textureIndex = 0;
  Vec2F textureOffset = {};
  for (auto& primitive : primitives) {
    if (auto tri = primitive.ptr<RenderTriangle>()) {
      tie(textureIndex, textureOffset) = addCurrentTexture(std::move(tri->texture));

      appendBufferVertex(tri->a, textureIndex, textureOffset, tri->c, tri->b);
      appendBufferVertex(tri->b, textureIndex, textureOffset, tri->a, tri->c);
      appendBufferVertex(tri->c, textureIndex, textureOffset, tri->b, tri->a);

    } else if (auto quad = primitive.ptr<RenderQuad>()) {
      tie(textureIndex, textureOffset) = addCurrentTexture(std::move(quad->texture));

      // = prev and next are altered - the diagonal across the quad is bad for the rounding check
      appendBufferVertex(quad->a, textureIndex, textureOffset, quad->d, quad->b);
      appendBufferVertex(quad->b, textureIndex, textureOffset, quad->a, quad->c); //
      appendBufferVertex(quad->c, textureIndex, textureOffset, quad->b, quad->d);

      appendBufferVertex(quad->a, textureIndex, textureOffset, quad->d, quad->b);
      appendBufferVertex(quad->c, textureIndex, textureOffset, quad->b, quad->d); //
      appendBufferVertex(quad->d, textureIndex, textureOffset, quad->c, quad->a);

    } else if (auto poly = primitive.ptr<RenderPoly>()) {
      if (poly->vertexes.size() > 2) {
        tie(textureIndex, textureOffset) = addCurrentTexture(std::move(poly->texture));

        for (size_t i = 1; i < poly->vertexes.size() - 1; ++i) {
            RenderVertex const& a = poly->vertexes[0],
                                b = poly->vertexes[i],
                                c = poly->vertexes[i + 1];
          appendBufferVertex(a, textureIndex, textureOffset, c, b);
          appendBufferVertex(b, textureIndex, textureOffset, a, c);
          appendBufferVertex(c, textureIndex, textureOffset, b, a);
        }
      }
    }
  }

  finishCurrentBuffer();

  for (auto const& vb : oldVertexBuffers)
    releasePooledVertexBuffer({vb.vertexBuffer, vb.byteCapacity});
}

bool OpenGlRenderer::logGlErrorSummary(String prefix) {
  if (GLenum error = glGetError()) {
    Logger::error("{}: ", prefix);
    do {
      if (error == GL_INVALID_ENUM) {
        Logger::error("GL_INVALID_ENUM");
      } else if (error == GL_INVALID_VALUE) {
        Logger::error("GL_INVALID_VALUE");
      } else if (error == GL_INVALID_OPERATION) {
        Logger::error("GL_INVALID_OPERATION");
      } else if (error == GL_INVALID_FRAMEBUFFER_OPERATION) {
        Logger::error("GL_INVALID_FRAMEBUFFER_OPERATION");
      } else if (error == GL_OUT_OF_MEMORY) {
        Logger::error("GL_OUT_OF_MEMORY");
#ifdef GL_STACK_UNDERFLOW
      } else if (error == GL_STACK_UNDERFLOW) {
        Logger::error("GL_STACK_UNDERFLOW");
#endif
#ifdef GL_STACK_OVERFLOW
      } else if (error == GL_STACK_OVERFLOW) {
        Logger::error("GL_STACK_OVERFLOW");
#endif
      } else {
        Logger::error("<UNRECOGNIZED GL ERROR>");
      }
    } while ((error = glGetError()));
    return true;
  }
  return false;
}

void OpenGlRenderer::uploadTextureImage(PixelFormat pixelFormat, Vec2U size, uint8_t const* data, TextureFiltering filtering, bool sameStorage) {
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

  Maybe<GLenum> internalFormat;
  GLenum format;
  GLenum type = GL_UNSIGNED_BYTE;
  if (pixelFormat == PixelFormat::RGB24)
    format = GL_RGB;
  else if (pixelFormat == PixelFormat::RGBA32)
    format = GL_RGBA;
  else if (pixelFormat == PixelFormat::BGR24)
    format = GL_BGR;
  else if (pixelFormat == PixelFormat::BGRA32)
    format = GL_BGRA;
  else {
    type = GL_FLOAT;
    // GLES 3 guarantees linear filtering for 16-bit float storage, but
    // 32-bit float filtering requires OES_texture_float_linear. The world
    // shader's four-tap bicubic sampling relies on linear filtering; falling
    // back to nearest produces a visible grid around lamps. Uploading FLOAT
    // data into 16F storage preserves HDR light values and interpolation.
    bool halfFloat = filtering == TextureFiltering::Linear && !supportsLinearFloatTextures();
    if (pixelFormat == PixelFormat::RGB_F) {
      internalFormat = halfFloat ? GL_RGB16F : GL_RGB32F;
      format = GL_RGB;
    } else if (pixelFormat == PixelFormat::RGBA_F) {
      internalFormat = halfFloat ? GL_RGBA16F : GL_RGBA32F;
      format = GL_RGBA;
    } else
      throw RendererException("Unsupported texture format in OpenGlRenderer::uploadTextureImage");
  }

  if (sameStorage) {
    // Update in place: respecifying storage (glTexImage2D) for a per-frame
    // streaming texture (e.g. the lightmap) forces the driver / translation
    // layer to allocate a fresh backing texture every frame -- host texture
    // caches grow without bound and per-frame cost degrades monotonically.
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, size[0], size[1], format, type, data);
  } else {
    glTexImage2D(GL_TEXTURE_2D, 0, internalFormat.value(format), size[0], size[1], 0, format, type, data);
  }
#ifdef STAR_SYSTEM_SWITCH
  int64_t bpp = (type == GL_FLOAT) ? 4 * (format == GL_RGBA ? 4 : 3) : (format == GL_RGBA ? 4 : 3);
  g_glTexUploadBytes.fetch_add((int64_t)size[0] * size[1] * bpp, std::memory_order_relaxed);
#endif
}

void OpenGlRenderer::flushImmediatePrimitives(Mat3F const& transformation) {
  if (m_immediatePrimitives.empty()) {
    m_scissorGroups.clear();
    // Callers flush before drawing directly (buffers, blits, clears); leave
    // GL clipping as requested for them.
    applyGlScissor(m_logicalScissorRect);
    return;
  }

  // Recording pass copies everything into the current segment while STILL
  // drawing normally below -- the recorded frame renders identically.
  if (m_recording && !m_recordingSegments.empty())
    m_recordingSegments.last().primitives.appendAll(m_immediatePrimitives);

  size_t total = m_immediatePrimitives.size();
  bool grouped = !m_recording && !m_scissorGroups.empty()
      && (m_scissorGroups.size() > 1 || m_scissorGroups[0].start > 0);
  if (!grouped) {
    // Everything pending was submitted under the current scissor.
    applyGlScissor(m_logicalScissorRect);
    m_immediateRenderBuffer->set(m_immediatePrimitives);
    m_immediatePrimitives.resize(0);
    renderGlBuffer(*m_immediateRenderBuffer, transformation);
    m_scissorGroups.clear();
    return;
  }

  // Groups: [0, first.start) used the scissor that was applied before the
  // first group began, then each group runs to the next one's start.
  List<ScissorGroup> groups;
  if (m_scissorGroups[0].start > 0)
    groups.append(ScissorGroup{0, m_scissorRect});
  groups.appendAll(take(m_scissorGroups));

  // A group whose primitives all lie inside its scissor renders identically
  // unclipped, so consecutive such groups share one unclipped draw. That
  // test is in untransformed screen space, so only merge for identity draws
  // (GUI); otherwise each group keeps its own scissor, as before.
  bool canMerge = transformation == Mat3F::identity();
  List<RenderPrimitive> pending = take(m_immediatePrimitives);
  auto drawRun = [&](size_t begin, size_t end, Maybe<RectI> const& scissor) {
    if (begin >= end)
      return;
    if (begin == 0 && end == total) {
      m_immediatePrimitives = std::move(pending);
    } else {
      m_immediatePrimitives.clear();
      m_immediatePrimitives.reserve(end - begin);
      for (size_t i = begin; i < end; ++i)
        m_immediatePrimitives.append(std::move(pending[i]));
    }
    applyGlScissor(scissor);
    m_immediateRenderBuffer->set(m_immediatePrimitives);
    m_immediatePrimitives.resize(0);
    renderGlBuffer(*m_immediateRenderBuffer, transformation);
  };

  // Swap primitives back temporarily so primitivesWithin can inspect them.
  m_immediatePrimitives = std::move(pending);
  struct Run { size_t begin; size_t end; Maybe<RectI> scissor; };
  List<Run> runs;
  for (size_t g = 0; g < groups.size(); ++g) {
    size_t begin = groups[g].start;
    size_t end = g + 1 < groups.size() ? groups[g + 1].start : total;
    if (begin >= end)
      continue;
    Maybe<RectI> scissor = groups[g].scissor;
    if (canMerge && (!scissor || primitivesWithin(begin, end, *scissor)))
      scissor = {};
    if (!runs.empty() && runs.last().end == begin && runs.last().scissor == scissor)
      runs.last().end = end;
    else
      runs.append(Run{begin, end, scissor});
  }
  pending = take(m_immediatePrimitives);

  for (auto const& run : runs)
    drawRun(run.begin, run.end, run.scissor);

  m_immediatePrimitives.clear();
  applyGlScissor(m_logicalScissorRect);
}

bool OpenGlRenderer::beginPrimitiveRecording() {
  if (m_recording)
    return false;
  flushImmediatePrimitives();
  m_recording = true;
  m_recordingSegments.clear();
  m_recordingSegments.append(RecordedSegment{m_scissorRect, {}});
  return true;
}

List<Renderer::RecordedSegment> OpenGlRenderer::endPrimitiveRecording() {
  if (!m_recording)
    return {};
  flushImmediatePrimitives();
  m_recording = false;
  // Scissor changes with no primitives under them (widget-tree walks set the
  // scissor for every widget, drawn or not) would replay as pointless
  // flush-inducing state changes; drop them.
  filter(m_recordingSegments, [](RecordedSegment const& segment) {
      return !segment.primitives.empty();
    });
  return std::move(m_recordingSegments);
}

void OpenGlRenderer::playPrimitiveRecording(List<RecordedSegment> const& recording) {
  for (auto const& segment : recording) {
    // setScissorRect flushes pending primitives itself when the scissor
    // actually changes, preserving the recorded draw grouping/order.
    setScissorRect(segment.scissor);
    m_immediatePrimitives.appendAll(segment.primitives);
  }
}

auto OpenGlRenderer::createGlTexture(ImageView const& image, TextureAddressing addressing, TextureFiltering filtering)
    ->RefPtr<GlLoneTexture> {
  auto glLoneTexture = make_ref<GlLoneTexture>();
  glLoneTexture->textureFiltering = filtering;
  glLoneTexture->textureAddressing = addressing;
  glLoneTexture->textureSize = image.size;

  glGenTextures(1, &glLoneTexture->textureId);
#ifdef STAR_SYSTEM_SWITCH
  g_glTextureNews.fetch_add(1, std::memory_order_relaxed);
#endif
  if (glLoneTexture->textureId == 0)
    throw RendererException("Could not generate texture in OpenGlRenderer::createGlTexture");

  glBindTexture(GL_TEXTURE_2D, glLoneTexture->textureId);

  if (addressing == TextureAddressing::Clamp) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  } else {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
  }

  glLoneTexture->textureFiltering = filtering;
  setTextureFiltering(glLoneTexture->textureFiltering);


  if (!image.empty()) {
    uploadTextureImage(image.format, image.size, image.data, filtering);
    glLoneTexture->textureBytes = (size_t)image.size[0] * image.size[1] * Star::bytesPerPixel(image.format);
    memoryAccountAdd(MemoryCategory::TextureAtlas, (int64_t)glLoneTexture->textureBytes);
  }

  return glLoneTexture;
}

auto OpenGlRenderer::createGlRenderBuffer() -> shared_ptr<GlRenderBuffer> {
  auto glrb = make_shared<GlRenderBuffer>();
  glrb->whiteTexture = m_whiteTexture;
  glrb->useMultiTexturing = m_useMultiTexturing;
  return glrb;
}

void OpenGlRenderer::renderGlBuffer(GlRenderBuffer const& renderBuffer, Mat3F const& transformation) {
  // GL calls are expensive per-call on translated/mobile drivers, so state
  // that does not vary per vertex buffer is issued once per renderGlBuffer,
  // and per-VB texture binds / size uniforms are skipped when unchanged from
  // the previous VB (the common case: consecutive buffers share the same
  // texture atlas).  The caches are call-local, so there is no cross-frame
  // staleness to manage.
  if (renderBuffer.vertexBuffers.empty())
    return;

  glUniformMatrix3fv(m_vertexTransformUniform, 1, GL_TRUE, transformation.ptr());

  for (auto const& p : m_currentEffect->textures) {
    if (p.second.textureValue) {
      glActiveTexture(GL_TEXTURE0 + p.second.textureUnit);
      glBindTexture(GL_TEXTURE_2D, p.second.textureValue->textureId);
    }
  }

  glEnableVertexAttribArray(m_positionAttribute);
  glEnableVertexAttribArray(m_texCoordAttribute);
  glEnableVertexAttribArray(m_colorAttribute);
  glEnableVertexAttribArray(m_dataAttribute);

  GLuint lastBound[MultiTextureCount];
  Vec2F lastSize[MultiTextureCount];
  for (size_t i = 0; i < MultiTextureCount; ++i) {
    lastBound[i] = 0;
    lastSize[i] = Vec2F(-1.0f, -1.0f);
  }

#ifdef STAR_SYSTEM_SWITCH
  extern std::atomic<int64_t> g_glDrawCalls, g_glTextureBinds;
#endif

  for (auto const& vb : renderBuffer.vertexBuffers) {
    if (m_currentEffect->includeVBTextures) {
      for (size_t i = 0; i < vb.textures.size(); ++i) {
        Vec2F size = Vec2F(vb.textures[i].size[0], vb.textures[i].size[1]);
        if (size != lastSize[i]) {
          glUniform2f(m_textureSizeUniforms[i], size[0], size[1]);
          lastSize[i] = size;
        }
        if (vb.textures[i].texture != lastBound[i]) {
          glActiveTexture(GL_TEXTURE0 + i);
          glBindTexture(GL_TEXTURE_2D, vb.textures[i].texture);
          lastBound[i] = vb.textures[i].texture;
#ifdef STAR_SYSTEM_SWITCH
          ++g_glTextureBinds;
#endif
        }
      }
    }

    glBindBuffer(GL_ARRAY_BUFFER, vb.vertexBuffer);

    // check if these exist (might not in mod shaders) so we don't get a bunch of useless errors
#define APPLY_IF_VALID(Func, Arg1, ...) \
    if (Arg1 != -1) Func(Arg1, __VA_ARGS__)

    if (m_positionAttribute != -1) glEnableVertexAttribArray(m_positionAttribute);
    if (m_texCoordAttribute != -1) glEnableVertexAttribArray(m_texCoordAttribute);
    if (m_colorAttribute != -1) glEnableVertexAttribArray(m_colorAttribute);
    if (m_dataAttribute != -1) glEnableVertexAttribArray(m_dataAttribute);

    APPLY_IF_VALID(glVertexAttribPointer,  m_positionAttribute, 2, GL_FLOAT,         GL_FALSE, sizeof(GlRenderVertex), (GLvoid*)offsetof(GlRenderVertex, pos));
    APPLY_IF_VALID(glVertexAttribPointer,  m_texCoordAttribute, 2, GL_FLOAT,         GL_FALSE, sizeof(GlRenderVertex), (GLvoid*)offsetof(GlRenderVertex, uv));
    APPLY_IF_VALID(glVertexAttribPointer,  m_colorAttribute,    4, GL_UNSIGNED_BYTE, GL_TRUE,  sizeof(GlRenderVertex), (GLvoid*)offsetof(GlRenderVertex, color));
    APPLY_IF_VALID(glVertexAttribIPointer, m_dataAttribute,     1, GL_INT,                     sizeof(GlRenderVertex), (GLvoid*)offsetof(GlRenderVertex, pack));
#undef APPLY_IF_VALID

    glDrawArrays(GL_TRIANGLES, 0, vb.vertexCount);
#ifdef STAR_SYSTEM_SWITCH
    ++g_glDrawCalls;
#endif
  }
}

//Assumes the passed effect program is currently in use.
void OpenGlRenderer::setupGlUniforms(Effect& effect, Vec2U screenSize) {
  m_positionAttribute = effect.getAttribute("vertexPosition");
  m_colorAttribute = effect.getAttribute("vertexColor");
  m_texCoordAttribute = effect.getAttribute("vertexTextureCoordinate");
  m_dataAttribute = effect.getAttribute("vertexData");

  m_textureUniforms.clear();
  m_textureSizeUniforms.clear();
  if (effect.includeVBTextures) {
    for (size_t i = 0; i < MultiTextureCount; ++i) {
      m_textureUniforms.append(effect.getUniform(strf("texture{}", i).c_str()));
      m_textureSizeUniforms.append(effect.getUniform(strf("textureSize{}", i).c_str()));
    }
  }
  m_screenSizeUniform = effect.getUniform("screenSize");
  m_vertexTransformUniform = effect.getUniform("vertexTransform");

  if (effect.includeVBTextures) {
    for (size_t i = 0; i < MultiTextureCount; ++i)
      glUniform1i(m_textureUniforms[i], i);
  }

  glUniform2f(m_screenSizeUniform, screenSize[0], screenSize[1]);
  
  for (auto& param : effect.scriptables) {
    auto ptr = &param.second;
    auto mvalue = ptr->parameterValue;
    if (mvalue) {
      RenderEffectParameter value = mvalue.value();
      if (auto v = value.ptr<bool>())
        glUniform1i(ptr->parameterUniform, *v);
      else if (auto v = value.ptr<int>())
        glUniform1i(ptr->parameterUniform, *v);
      else if (auto v = value.ptr<float>())
        glUniform1f(ptr->parameterUniform, *v);
      else if (auto v = value.ptr<Vec2F>())
        glUniform2f(ptr->parameterUniform, (*v)[0], (*v)[1]);
      else if (auto v = value.ptr<Vec3F>())
        glUniform3f(ptr->parameterUniform, (*v)[0], (*v)[1], (*v)[2]);
      else if (auto v = value.ptr<Vec4F>())
        glUniform4f(ptr->parameterUniform, (*v)[0], (*v)[1], (*v)[2], (*v)[3]);
    }
  }
}

RefPtr<OpenGlRenderer::GlFrameBuffer> OpenGlRenderer::getGlFrameBuffer(String const& id) {
  if (auto ptr = m_frameBuffers.ptr(id))
    return *ptr;
  else
    throw RendererException::format("Frame buffer '{}' does not exist", id);
}

void OpenGlRenderer::blitGlFrameBuffer(RefPtr<GlFrameBuffer> const& frameBuffer, bool const& useAlt) {
#ifdef STAR_SYSTEM_SWITCH
  static int64_t s_blitRan = 0, s_blitSkipped = 0;
  if (frameBuffer->blitted)
    ++s_blitSkipped;
  else
    ++s_blitRan;
  if ((s_blitRan + s_blitSkipped) % 300 == 0)
    Logger::info("[blit] ran={} skipped={} draw-fbo-target={} screenViewport={}x{} offset={},{}",
        s_blitRan, s_blitSkipped, m_screenFbo, m_screenViewportSize[0], m_screenViewportSize[1], m_screenOffset[0], m_screenOffset[1]);
#endif

  auto& viewport = m_screenViewportSize;
  auto& off  = m_screenOffset;
  // Read region is the framebuffer's ACTUAL content size (which may be downscaled
  // by sizeDiv/sizeMul), and we blit it stretched to the full screen viewport. This
  // both fixes a latent bug (the source rect previously assumed full screen size)
  // and implements the upscale for render-scaled framebuffers.
  Vec2U src = frameBuffer->texture->textureSize;
  Vec2U destination = m_currentFrameBuffer ? m_currentFrameBuffer->texture->textureSize : viewport;
  Vec2U offset = m_currentFrameBuffer ? Vec2U() : off;
  bool scaled = src != destination;
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_currentFrameBuffer ? m_currentFrameBuffer->id : m_screenFbo);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, (useAlt && frameBuffer->hasAlt) ? frameBuffer->altId : frameBuffer->id);
  glBlitFramebuffer(
    0, 0, src[0], src[1],
    offset[0], offset[1], offset[0] + destination[0], offset[1] + destination[1],
    GL_COLOR_BUFFER_BIT, scaled ? GL_LINEAR : GL_NEAREST
  );
}

void OpenGlRenderer::switchGlFrameBuffer(RefPtr<GlFrameBuffer> const& frameBuffer) {
  if (m_currentFrameBuffer == frameBuffer && !frameBuffer->justSwapped)
    return;
  
  frameBuffer->justSwapped = false;
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER, frameBuffer->id);
  // Premultiplied overlay targets accumulate premultiplied color plus correct
  // coverage in alpha; everything else uses the standard blend.
  if (frameBuffer->premultiplied)
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  else
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
  m_currentFrameBuffer = frameBuffer;
}

GLuint OpenGlRenderer::Effect::getAttribute(String const& name) {
  auto find = attributes.find(name);
  if (find == attributes.end()) {
    GLuint attrib = glGetAttribLocation(program, name.utf8Ptr());
    attributes[name] = attrib;
    return attrib;
  }
  return find->second;
}

GLuint OpenGlRenderer::Effect::getUniform(String const& name) {
  auto find = uniforms.find(name);
  if (find == uniforms.end()) {
    GLuint uniform = glGetUniformLocation(program, name.utf8Ptr());
    uniforms[name] = uniform;
    return uniform;
  }
  return find->second;
}


}

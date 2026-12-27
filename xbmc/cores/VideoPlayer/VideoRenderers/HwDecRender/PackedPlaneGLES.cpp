/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PackedPlaneGLES.h"

#include "utils/log.h"

#include <initializer_list>

#include <GLES3/gl3.h>

namespace
{
constexpr const char* VERTEX = R"(#version 300 es
void main()
{
  gl_Position = vec4(vec2(gl_VertexID & 1, gl_VertexID >> 1) * 4.0 - 1.0, 0.0, 1.0);
}
)";

constexpr const char* FRAGMENT = R"(#version 300 es
precision highp float;
precision highp int;
uniform highp sampler2D plane;
uniform ivec3 packing; // bytes of a texel, bytes of a pixel, 1 when 10 bit
out vec4 color;
void main()
{
  ivec2 at = ivec2(gl_FragCoord.xy);
  int first = at.x * packing.y;
  vec4 texel;
  if (packing.x == 4)
  {
    texel = texelFetch(plane, ivec2(first / 4, at.y), 0);
    if (first % 4 == 2)
      texel = texel.zwxy;
  }
  else
  {
    texel.x = texelFetch(plane, ivec2(first, at.y), 0).r;
    texel.y = texelFetch(plane, ivec2(first + 1, at.y), 0).r;
    if (packing.y == 4)
    {
      texel.z = texelFetch(plane, ivec2(first + 2, at.y), 0).r;
      texel.w = texelFetch(plane, ivec2(first + 3, at.y), 0).r;
    }
  }
  if (packing.z == 1)
  {
    ivec4 v = ivec4(texel * 255.0 + 0.5);
    texel.xy = vec2((v.xz >> 6) | (v.yw << 2)) / 1023.0;
    if (packing.y == 2)
      texel.y = 0.0;
  }
  color = vec4(texel.xy, 0.0, 1.0);
}
)";

GLint GetInteger(GLenum name)
{
  GLint value = 0;
  glGetIntegerv(name, &value);
  return value;
}
} // namespace

CPackedPlaneGLES::~CPackedPlaneGLES()
{
  if (m_program)
    glDeleteProgram(m_program);
  if (m_framebuffer)
    glDeleteFramebuffers(1, &m_framebuffer);
  if (m_vertexArray)
    glDeleteVertexArrays(1, &m_vertexArray);
}

bool CPackedPlaneGLES::Create()
{
  m_program = glCreateProgram();
  for (const GLenum type : {GL_VERTEX_SHADER, GL_FRAGMENT_SHADER})
  {
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, type == GL_VERTEX_SHADER ? &VERTEX : &FRAGMENT, nullptr);
    glCompileShader(shader);
    glAttachShader(m_program, shader);
    glDeleteShader(shader);
  }
  glLinkProgram(m_program);
  GLint linked = GL_FALSE;
  glGetProgramiv(m_program, GL_LINK_STATUS, &linked);
  if (!linked)
  {
    char text[1024] = {};
    glGetProgramInfoLog(m_program, sizeof(text), nullptr, text);
    CLog::LogF(LOGERROR, "no shader: {}", text);
    return false;
  }
  glGenFramebuffers(1, &m_framebuffer);
  glGenVertexArrays(1, &m_vertexArray);
  return true;
}

bool CPackedPlaneGLES::Unpack(const Plane& plane, GLuint& output)
{
  if (m_failed || (!m_program && !Create()))
  {
    m_failed = true;
    return false;
  }

  GLint viewport[4];
  glGetIntegerv(GL_VIEWPORT, viewport);
  GLboolean mask[4];
  glGetBooleanv(GL_COLOR_WRITEMASK, mask);
  const GLint framebuffer = GetInteger(GL_FRAMEBUFFER_BINDING);
  const GLint program = GetInteger(GL_CURRENT_PROGRAM);
  const GLint vertexArray = GetInteger(GL_VERTEX_ARRAY_BINDING);
  const GLboolean blend = glIsEnabled(GL_BLEND);
  const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);

  if (!output)
  {
    glGenTextures(1, &output);
    glBindTexture(GL_TEXTURE_2D, output);
    glTexStorage2D(GL_TEXTURE_2D, 1, plane.deep ? GL_RGB10_A2 : GL_RG8, plane.width, plane.height);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  }

  glBindFramebuffer(GL_FRAMEBUFFER, m_framebuffer);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, output, 0);
  const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
  if (complete)
  {
    glViewport(0, 0, plane.width, plane.height);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glUseProgram(m_program);
    glBindVertexArray(m_vertexArray);
    glBindTexture(GL_TEXTURE_2D, plane.texture);
    glUniform1i(glGetUniformLocation(m_program, "plane"), GetInteger(GL_ACTIVE_TEXTURE) - GL_TEXTURE0);
    glUniform3i(glGetUniformLocation(m_program, "packing"), plane.texelBytes, plane.pixelBytes,
                plane.deep ? 1 : 0);
    const GLenum attachment = GL_COLOR_ATTACHMENT0;
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &attachment);
    glDrawArrays(GL_TRIANGLES, 0, 3);
  }
  else
  {
    CLog::LogF(LOGERROR, "cannot draw to a texture of {}x{}", plane.width, plane.height);
    m_failed = true;
  }

  glBindTexture(GL_TEXTURE_2D, 0);
  glBindVertexArray(vertexArray);
  glUseProgram(program);
  if (blend)
    glEnable(GL_BLEND);
  if (scissor)
    glEnable(GL_SCISSOR_TEST);
  glColorMask(mask[0], mask[1], mask[2], mask[3]);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
  glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
  return complete;
}

/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "system_gl.h"

/*!
 * \brief Turns a plane that was imported as plain bytes into a texture that can be sampled.
 *
 * For drivers that import neither 16 bit nor two channel planes.
 */
class CPackedPlaneGLES
{
public:
  struct Plane
  {
    GLuint texture;
    int texelBytes; //!< in each texel of the texture, 1 or 4
    int pixelBytes; //!< in each pixel of the plane, 2 or 4
    bool deep; //!< 10 bit in the high bits of 16, otherwise 8 bit
    int width;
    int height;
  };

  ~CPackedPlaneGLES();

  //! \brief Creates the output texture when it is 0. The caller deletes it.
  bool Unpack(const Plane& plane, GLuint& output);

private:
  bool Create();

  GLuint m_program{0};
  GLuint m_framebuffer{0};
  GLuint m_vertexArray{0};
  bool m_failed{false};
};

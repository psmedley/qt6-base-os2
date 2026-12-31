# Copyright (C) 2022 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR BSD-3-Clause

if(NOT TARGET Qt6::Gui)
    return()
endif()
add_subdirectory(platform)
qt_internal_add_example(rasterwindow)
# QRhi needs OpenGL, Vulkan, Direct3D or Metal; OS/2 has only OpenGL (through OSMesa8.dll)
if(NOT OS2 OR QT_FEATURE_opengl)
    qt_internal_add_example(rhiwindow)
endif()

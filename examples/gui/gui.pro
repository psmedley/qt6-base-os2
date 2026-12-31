requires(qtHaveModule(gui))

TEMPLATE     = subdirs
QT_FOR_CONFIG += gui
CONFIG += no_docs_target

SUBDIRS += rasterwindow
# QRhi needs OpenGL, Vulkan, Direct3D or Metal; OS/2 has only OpenGL (through OSMesa8.dll)
!os2|qtConfig(opengl): SUBDIRS += rhiwindow

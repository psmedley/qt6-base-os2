requires(qtHaveModule(gui))

TEMPLATE     = subdirs
QT_FOR_CONFIG += gui
CONFIG += no_docs_target

SUBDIRS += rasterwindow
# QRhi needs OpenGL, Vulkan, Direct3D or Metal; OS/2 has none of them
!os2: SUBDIRS += rhiwindow

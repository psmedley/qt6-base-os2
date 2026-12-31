requires(qtHaveModule(widgets))

TEMPLATE      = subdirs
CONFIG += no_docs_target

SUBDIRS       = \
                animation \
                desktop \
                dialogs \
                draganddrop \
                gallery \
                gestures \
                graphicsview \
                itemviews \
                layouts \
                mainwindows \
                painting \
                rhi \
                richtext \
                tools \
                touch \
                tutorials \
                widgets

contains(DEFINES, QT_NO_CURSOR): SUBDIRS -= mainwindows
!qtConfig(draganddrop): SUBDIRS -= draganddrop
!qtConfig(animation): SUBDIRS -= animation
# QRhiWidget needs a GPU API; on OS/2 only OpenGL is there
os2:!qtConfig(opengl): SUBDIRS -= rhi

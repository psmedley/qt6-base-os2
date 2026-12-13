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
os2: SUBDIRS -= rhi  # QRhiWidget needs a GPU graphics API, which OS/2 doesn't have

// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#ifndef QOS2INPUTCONTEXT_H
#define QOS2INPUTCONTEXT_H

#include "qos2context.h"

#include <QtCore/QPointer>

#include <qpa/qplatforminputcontext.h>

// Definitions from os2im.h of the OS/2 Toolkit (missing in EMX headers).
#ifndef OS2IM_INCLUDED

typedef LHANDLE HIMI;
typedef HIMI *PHIMI;

#define CP_ATTR_TARGET_CONVERTED        1

#define REQ_CONVERSIONSTRING            3

#define SCI_NOIME                       1
#define SCI_SETBYID                     4

#define CNV_CANCEL                      1

#define WM_IMEREQUEST                   0x00c6

#define IMR_CONVRESULT                  3

#define IMR_CONV_CONVERSIONSTRING       0x00000001
#define IMR_CONV_CONVERSIONATTR         0x00000002
#define IMR_CONV_CONVERSIONCLAUSE       0x00000004
#define IMR_CONV_CURSORPOS              0x00000040
#define IMR_CONV_INSERTCHAR             0x00000200
#define IMR_CONV_NOMOVECARET            0x00000400
#define IMR_CONV_CONVERSIONPOS          0x00001000

#define IMR_RESULT_RESULTSTRING         0x00010000

#define WM_IMENOTIFY                    0x00c7

#define IMN_STARTCONVERSION             1
#define IMN_ENDCONVERSION               2

#endif // OS2IM_INCLUDED

QT_BEGIN_NAMESPACE

class QOS2InputContext : public QPlatformInputContext
{
    Q_DISABLE_COPY_MOVE(QOS2InputContext)
    Q_OBJECT

    struct CompositionContext
    {
        HWND hwnd = NULLHANDLE;
        QString composition;
        int position = 0;
        bool isComposing = false;
        QPointer<QObject> focusObject;
    };

public:
    explicit QOS2InputContext();
    ~QOS2InputContext() override;

    bool isValid() const override;
    bool hasCapability(Capability capability) const override;

    void reset() override;
    void update(Qt::InputMethodQueries) override;
    void setFocusObject(QObject *object) override;

    bool startComposition(HWND hwnd);
    bool composition(HWND hwnd, ULONG flags);
    bool endComposition(HWND hwnd);
    inline bool isComposing() const { return mCompositionContext.isComposing; }

    static bool cursorRectangle(HWND hwnd, PRECTL prcl);

private slots:
    void cursorRectChanged();

private:
    void initContext(HWND hwnd, QObject *focusObject);
    void doneContext();
    void startContextComposition();
    void endContextComposition();
    void updateEnabled();

    void setImeEnabled(HWND hwnd, bool enabled);

    CompositionContext mCompositionContext;
    bool mCursorCreated = false;
    bool mEndCompositionRecursionGuard = false;

    // Last IME state set by updateEnabled().
    HWND mImeHwnd = NULLHANDLE;
    bool mImeEnabled = false;

    // IME detached by setImeEnabled() and its modes, to be restored.
    ULONG mSavedImeId = 0;
    ULONG mSavedInputMode = 0;
    ULONG mSavedConversionMode = 0;
    bool mImeSaved = false;
};

QT_END_NAMESPACE

#endif // QOS2INPUTCONTEXT_H

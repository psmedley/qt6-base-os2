// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "qos2inputcontext.h"
#include "qos2window.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QScopedPointer>

#include <QtGui/QGuiApplication>
#include <QtGui/QInputMethod>
#include <QtGui/QInputMethodEvent>
#include <QtGui/QPalette>
#include <QtGui/QTextCharFormat>
#include <QtGui/QWindow>

QT_BEGIN_NAMESPACE

namespace {

// OS2IM.DLL entry points, resolved at runtime by ordinal (see os2im.lib of
// the OS/2 Toolkit) since the DLL is present only on DBCS systems.
HMODULE hmodOS2IM = NULLHANDLE;
APIRET (APIENTRY *im32GetInstance)(HWND, PHIMI);
APIRET (APIENTRY *im32ReleaseInstance)(HWND, HIMI);
APIRET (APIENTRY *im32GetConversionString)(HIMI, ULONG, PVOID, PULONG);
APIRET (APIENTRY *im32GetResultString)(HIMI, ULONG, PVOID, PULONG);
APIRET (APIENTRY *im32QueryIMMode)(HIMI, PULONG, PULONG);
APIRET (APIENTRY *im32SetIMMode)(HIMI, ULONG, ULONG);
APIRET (APIENTRY *im32QueryCurrentIME)(HIMI, PULONG);
APIRET (APIENTRY *im32SetCurrentIME)(HIMI, ULONG, ULONG);
APIRET (APIENTRY *im32RequestIme)(HIMI, ULONG, ULONG, ULONG);

void loadIme()
{
    if (hmodOS2IM)
        return;

    CHAR szName[CCHMAXPATH];
    APIRET rc = DosLoadModule(szName, sizeof(szName), "OS2IM", &hmodOS2IM);

    if (!rc)
        rc = DosQueryProcAddr(hmodOS2IM, 104, NULL, (PFN *)&im32GetInstance);
    if (!rc)
        rc = DosQueryProcAddr(hmodOS2IM, 106, NULL, (PFN *)&im32ReleaseInstance);
    if (!rc)
        rc = DosQueryProcAddr(hmodOS2IM, 118, NULL, (PFN *)&im32GetConversionString);
    if (!rc)
        rc = DosQueryProcAddr(hmodOS2IM, 122, NULL, (PFN *)&im32GetResultString);
    if (!rc)
        rc = DosQueryProcAddr(hmodOS2IM, 127, NULL, (PFN *)&im32QueryIMMode);
    if (!rc)
        rc = DosQueryProcAddr(hmodOS2IM, 128, NULL, (PFN *)&im32SetIMMode);
    if (!rc)
        rc = DosQueryProcAddr(hmodOS2IM, 136, NULL, (PFN *)&im32QueryCurrentIME);
    if (!rc)
        rc = DosQueryProcAddr(hmodOS2IM, 137, NULL, (PFN *)&im32SetCurrentIME);
    if (!rc)
        rc = DosQueryProcAddr(hmodOS2IM, 131, NULL, (PFN *)&im32RequestIme);

    if (rc) {
        qCDebug(lcQpaInputMethods) << "OS2IM is not available, rc" << rc;
        if (hmodOS2IM)
            DosFreeModule(hmodOS2IM);
        hmodOS2IM = NULLHANDLE;
    }
}

inline QByteArray debugComposition(ULONG flags)
{
    QByteArray str;
    if (flags & IMR_RESULT_RESULTSTRING)
        str += "RESULTSTRING ";
    if (flags & IMR_CONV_CONVERSIONSTRING)
        str += "CONVERSIONSTRING ";
    if (flags & IMR_CONV_CONVERSIONATTR)
        str += "CONVERSIONATTR ";
    if (flags & IMR_CONV_CURSORPOS)
        str += "CURSORPOS ";
    if (flags & IMR_CONV_CONVERSIONCLAUSE)
        str += "CONVERSIONCLAUSE ";
    if (flags & IMR_CONV_INSERTCHAR)
        str += "INSERTCHAR ";
    if (flags & IMR_CONV_NOMOVECARET)
        str += "NOMOVECARET ";
    if (flags & IMR_CONV_CONVERSIONPOS)
        str += "CONVERSIONPOS ";
    return str;
}

// Cancel current IME conversion.
void imeCancelConversion(HWND hwnd)
{
    HIMI himi;
    if (im32GetInstance(hwnd, &himi))
        return;
    im32RequestIme(himi, REQ_CONVERSIONSTRING, CNV_CANCEL, 0);
    im32ReleaseInstance(hwnd, himi);
}

enum { BufferSize = 256 };

// Strings returned by OS2IM are in the process code page (may be DBCS), all
// positions and attributes are per byte.

QByteArray conversionData(HIMI himi, ULONG index)
{
    char buffer[BufferSize];
    ULONG len = sizeof(buffer);
    if (im32GetConversionString(himi, index, buffer, &len))
        return QByteArray();
    return QByteArray(buffer, qsizetype(qMin<ULONG>(len, sizeof(buffer))));
}

QByteArray resultData(HIMI himi)
{
    char buffer[BufferSize];
    ULONG len = sizeof(buffer);
    if (im32GetResultString(himi, IMR_RESULT_RESULTSTRING, buffer, &len))
        return QByteArray();
    return QByteArray(buffer, qsizetype(qMin<ULONG>(len, sizeof(buffer))));
}

// Number of characters in the first byteLen bytes of str.
inline int charCount(const QByteArray &str, int byteLen)
{
    return int(QString::fromLocal8Bit(str.constData(),
                                      qBound(qsizetype(0), qsizetype(byteLen), str.size())).size());
}

// Cursor position in characters within the conversion string str.
int conversionCursorPos(HIMI himi, const QByteArray &str)
{
    ULONG cursorPos = 0;
    ULONG len = sizeof(cursorPos);
    if (im32GetConversionString(himi, IMR_CONV_CURSORPOS, &cursorPos, &len))
        return 0;
    return charCount(str, int(cursorPos));
}

// Determine the converted string range as pair of start/length (in characters)
// to be selected within the conversion string str.
void conversionConvertedRange(HIMI himi, const QByteArray &str, int *selStart, int *selLength)
{
    *selStart = *selLength = 0;
    // Find the range of bytes with CP_ATTR_TARGET_CONVERTED set.
    const QByteArray attr = conversionData(himi, IMR_CONV_CONVERSIONATTR);
    const int attrLength = int(attr.size());
    int start = 0;
    while (start < attrLength && !(attr.at(start) & CP_ATTR_TARGET_CONVERTED))
        start++;
    if (start < attrLength) {
        int end = start + 1;
        while (end < attrLength && (attr.at(end) & CP_ATTR_TARGET_CONVERTED))
            end++;
        *selStart = charCount(str, start);
        *selLength = charCount(str, end) - *selStart;
    }
}

enum StandardFormat {
    PreeditFormat,
    SelectionFormat
};

QTextFormat standardFormat(StandardFormat format)
{
    QTextCharFormat result;
    switch (format) {
    case PreeditFormat:
        result.setUnderlineStyle(QTextCharFormat::DashUnderline);
        break;
    case SelectionFormat: {
        const QPalette palette = QGuiApplication::palette();
        const QColor background = palette.text().color();
        result.setBackground(QBrush(background));
        result.setForeground(palette.window());
        break;
    }
    }
    return result;
}

// Create a list of markup attributes for QInputMethodEvent
// to display the selected part of the intermediate composition
// result differently.
QList<QInputMethodEvent::Attribute> intermediateMarkup(int position, int compositionLength,
                                                       int selStart, int selLength)
{
    QList<QInputMethodEvent::Attribute> attributes;
    if (selStart > 0)
        attributes << QInputMethodEvent::Attribute(QInputMethodEvent::TextFormat, 0, selStart,
                                                   standardFormat(PreeditFormat));
    if (selLength)
        attributes << QInputMethodEvent::Attribute(QInputMethodEvent::TextFormat, selStart, selLength,
                                                   standardFormat(SelectionFormat));
    if (selStart + selLength < compositionLength)
        attributes << QInputMethodEvent::Attribute(QInputMethodEvent::TextFormat, selStart + selLength,
                                                   compositionLength - selStart - selLength,
                                                   standardFormat(PreeditFormat));
    if (position >= 0)
        attributes << QInputMethodEvent::Attribute(QInputMethodEvent::Cursor, position, selLength ? 0 : 1, QVariant());
    return attributes;
}

} // unnamed namespace

/*!
    \class QOS2InputContext
    \brief OS/2 input context implementation.

    Handles input of DBCS characters (East Asian languages) through OS2IM.

    The IME sends WM_IMENOTIFY (IMN_STARTCONVERSION, IMN_ENDCONVERSION) and
    WM_IMEREQUEST (IMR_CONVRESULT) to the focus window which trigger
    startComposition(), endComposition() and composition(), respectively.

    composition() determines the markup of the conversion string and/or the
    result string and sends that to the focus object. If the focus object
    accepts it, WM_IMEREQUEST is consumed and the IME does not generate WM_CHAR
    messages for the result string.

    The IME window position is reported via WM_QUERYCONVERTPOS, see
    cursorRectangle(). A hidden PM cursor is also kept at the cursor position
    during composition.

    \internal
*/

QOS2InputContext::QOS2InputContext()
{
    loadIme();

    connect(QGuiApplication::inputMethod(), &QInputMethod::cursorRectangleChanged,
            this, &QOS2InputContext::cursorRectChanged);
}

QOS2InputContext::~QOS2InputContext()
{
}

bool QOS2InputContext::isValid() const
{
    return hmodOS2IM != NULLHANDLE;
}

bool QOS2InputContext::hasCapability(Capability capability) const
{
    switch (capability) {
    case QPlatformInputContext::HiddenTextCapability:
        return false; // Do not use IME for password entry fields.
    default:
        break;
    }
    return true;
}

/*!
    \brief Cancels a composition.
*/

void QOS2InputContext::reset()
{
    if (!mCompositionContext.hwnd)
        return;
    qCDebug(lcQpaInputMethods) << __FUNCTION__;
    if (mCompositionContext.isComposing && !mCompositionContext.focusObject.isNull()) {
        QInputMethodEvent event;
        if (!mCompositionContext.composition.isEmpty())
            event.setCommitString(mCompositionContext.composition);
        QCoreApplication::sendEvent(mCompositionContext.focusObject, &event);
        endContextComposition();
    }
    imeCancelConversion(mCompositionContext.hwnd);
    doneContext();
}

void QOS2InputContext::setFocusObject(QObject *)
{
    if (mCompositionContext.isComposing)
        reset();
    // Always apply the IME state on focus change.
    mImeHwnd = NULLHANDLE;
    updateEnabled();
}

void QOS2InputContext::update(Qt::InputMethodQueries queries)
{
    if (queries & Qt::ImEnabled)
        updateEnabled();
    QPlatformInputContext::update(queries);
}

void QOS2InputContext::updateEnabled()
{
    if (!hmodOS2IM || !QGuiApplication::focusObject())
        return;
    QWindow *window = QGuiApplication::focusWindow();
    QOS2Window *platformWindow = window ? static_cast<QOS2Window *>(window->handle()) : nullptr;
    if (!platformWindow)
        return;
    const bool accepted = inputMethodAccepted();
    // Avoid changing the IME on every update (e.g. on cursor movement).
    if (platformWindow->hwnd() == mImeHwnd && accepted == mImeEnabled)
        return;
    qCDebug(lcQpaInputMethods) << __FUNCTION__ << window << "accepted=" << accepted;
    setImeEnabled(platformWindow->hwnd(), accepted);
    mImeHwnd = platformWindow->hwnd();
    mImeEnabled = accepted;
}

void QOS2InputContext::setImeEnabled(HWND hwnd, bool enabled)
{
    // Detach the IME from the instance to disable it, and attach the saved
    // one again to enable it. Then neither the conversion nor the input mode
    // change (e.g. Hangeul/alphanumeric) is done while disabled. The IME
    // starts with its initial input mode when attached, so restore the saved
    // one to keep e.g. Hangeul mode.
    HIMI himi;
    if (im32GetInstance(hwnd, &himi))
        return;
    APIRET rc = NO_ERROR;
    if (enabled) {
        if (mImeSaved) {
            rc = im32SetCurrentIME(himi, SCI_SETBYID, mSavedImeId);
            if (!rc)
                rc = im32SetIMMode(himi, mSavedInputMode, mSavedConversionMode);
            mImeSaved = false;
            qCDebug(lcQpaInputMethods) << __FUNCTION__ << "restore IME" << Qt::hex
                << mSavedImeId << "mode" << mSavedInputMode << mSavedConversionMode
                << "rc" << rc;
        }
    } else if (!mImeSaved) {
        ULONG imeId = 0;
        rc = im32QueryCurrentIME(himi, &imeId);
        if (!rc)
            rc = im32QueryIMMode(himi, &mSavedInputMode, &mSavedConversionMode);
        if (!rc) {
            mSavedImeId = imeId;
            mImeSaved = true;
            rc = im32SetCurrentIME(himi, SCI_NOIME, 0);
        }
        qCDebug(lcQpaInputMethods) << __FUNCTION__ << "detach IME" << Qt::hex
            << imeId << "mode" << mSavedInputMode << mSavedConversionMode << "rc" << rc;
    }
    im32ReleaseInstance(hwnd, himi);
}

/*!
    \brief Returns the cursor rectangle of the focus object in coordinates of \a hwnd.

    \a prcl is not changed if there is no valid cursor rectangle.
*/

bool QOS2InputContext::cursorRectangle(HWND hwnd, PRECTL prcl)
{
    QOS2Window *platformWindow = QOS2Window::PlatformWindow(hwnd);
    QWindow *focusWindow = QGuiApplication::focusWindow();
    if (!platformWindow || !focusWindow)
        return false;

    const QRectF cursorRectangleF = QGuiApplication::inputMethod()->cursorRectangle();
    if (!cursorRectangleF.isValid())
        return false;

    QRect cursorRectangle = cursorRectangleF.toRect();

    // The IME window position is relative to the window with the PM focus
    // which may be different from the Qt focus window.
    QWindow *window = platformWindow->window();
    if (window != focusWindow)
        cursorRectangle.moveTopLeft(window->mapFromGlobal(focusWindow->mapToGlobal(cursorRectangle.topLeft())));

    *prcl = QOS2::ToRECTL(cursorRectangle, platformWindow->geometry().height());
    return true;
}

/*!
    \brief Moves the hidden cursor along with the cursor rectangle of the focus object.
*/

void QOS2InputContext::cursorRectChanged()
{
    if (!mCursorCreated)
        return;

    RECTL rcl;
    if (!cursorRectangle(mCompositionContext.hwnd, &rcl))
        return;

    qCDebug(lcQpaInputMethods) << __FUNCTION__ << rcl.xLeft << rcl.yBottom;

    WinCreateCursor(mCompositionContext.hwnd, rcl.xLeft, rcl.yBottom, 0, 0, CURSOR_SETPOS, NULL);
}

bool QOS2InputContext::startComposition(HWND hwnd)
{
    if (!hmodOS2IM)
        return false;
    QObject *fo = QGuiApplication::focusObject();
    qCDebug(lcQpaInputMethods) << __FUNCTION__ << fo << Qt::hex << hwnd;
    if (!fo)
        return false;
    initContext(hwnd, fo);
    startContextComposition();
    return true;
}

void QOS2InputContext::startContextComposition()
{
    if (mCompositionContext.isComposing) {
        qWarning("%s: Called out of sequence.", __FUNCTION__);
        return;
    }
    mCompositionContext.isComposing = true;
    mCompositionContext.composition.clear();
    mCompositionContext.position = 0;
    cursorRectChanged(); // position cursor initially.
}

void QOS2InputContext::endContextComposition()
{
    if (!mCompositionContext.isComposing) {
        qWarning("%s: Called out of sequence.", __FUNCTION__);
        return;
    }
    mCompositionContext.composition.clear();
    mCompositionContext.position = 0;
    mCompositionContext.isComposing = false;
}

/*!
    \brief Notify focus object about markup or final text.
*/

bool QOS2InputContext::composition(HWND hwnd, ULONG flags)
{
    qCDebug(lcQpaInputMethods) << '>' << __FUNCTION__ << mCompositionContext.focusObject
        << debugComposition(flags) << " composing=" << mCompositionContext.isComposing;
    if (!hmodOS2IM)
        return false;

    HIMI himi;
    if (im32GetInstance(hwnd, &himi))
        return false;

    const ULONG conversionFlags =
        IMR_CONV_CONVERSIONSTRING | IMR_CONV_CONVERSIONATTR | IMR_CONV_CURSORPOS;

    QString composition;
    int position = 0;
    int selStart = 0;
    int selLength = 0;
    if (flags & conversionFlags) {
        // Some intermediate composition result.
        const QByteArray str = conversionData(himi, IMR_CONV_CONVERSIONSTRING);
        composition = QString::fromLocal8Bit(str);
        position = conversionCursorPos(himi, str);
        conversionConvertedRange(himi, str, &selStart, &selLength);
        if ((flags & IMR_CONV_INSERTCHAR) && (flags & IMR_CONV_NOMOVECARET)) {
            // make Korean work correctly. Hope this is correct for all IMEs
            selStart = 0;
            selLength = int(composition.size());
        }
        if (!selLength)
            selStart = 0;
    }

    QString commit;
    if (flags & IMR_RESULT_RESULTSTRING) {
        // A fixed result, return the converted string
        commit = QString::fromLocal8Bit(resultData(himi));
    }

    im32ReleaseInstance(hwnd, himi);

    // Do nothing if there is nothing to show or commit. The IME sends e.g.
    // IMR_CONV_CONVERSIONPOS alone after a new conversion string, and an empty
    // conversion string after IMN_ENDCONVERSION. Sending an empty event would
    // remove the pre-edit text of the focus object, and starting a composition
    // would leave an empty one behind. Deleting the last character of the
    // composition is handled by endComposition() as the IME sends
    // IMN_ENDCONVERSION then.
    if (composition.isEmpty() && commit.isEmpty())
        return true;

    // IMN_STARTCONVERSION may be missing, start the composition here then.
    if (mCompositionContext.hwnd != hwnd && !startComposition(hwnd))
        return false;
    if (mCompositionContext.focusObject.isNull())
        return false;

    QScopedPointer<QInputMethodEvent> event;
    if (!composition.isEmpty()) {
        if (!mCompositionContext.isComposing)
            startContextComposition();
        // Parametrize event with attribute sequence specifying the formatting
        // of the converted part.
        mCompositionContext.composition = composition;
        mCompositionContext.position = position;
        event.reset(new QInputMethodEvent(composition,
                                          intermediateMarkup(position, int(composition.size()),
                                                             selStart, selLength)));
    } else {
        event.reset(new QInputMethodEvent);
    }

    if (!commit.isEmpty()) {
        event->setCommitString(commit);
        // Keep composing if a new conversion string comes along.
        if (mCompositionContext.isComposing && composition.isEmpty())
            endContextComposition();
    }

    const bool result = QCoreApplication::sendEvent(mCompositionContext.focusObject, event.data());
    qCDebug(lcQpaInputMethods) << '<' << __FUNCTION__ << "sending markup="
        << event->attributes().size() << " commit=" << event->commitString()
        << " to " << mCompositionContext.focusObject << " returns " << result;
    cursorRectChanged();
    return result;
}

bool QOS2InputContext::endComposition(HWND hwnd)
{
    qCDebug(lcQpaInputMethods) << __FUNCTION__ << mEndCompositionRecursionGuard << Qt::hex << hwnd;
    // Some IMEs (e.g. Google Pinyin on Windows) end the composition again
    // when it is cancelled with REQ_CONVERSIONSTRING/CNV_CANCEL, so protect
    // ourselves against that.
    if (!hmodOS2IM || mEndCompositionRecursionGuard || mCompositionContext.hwnd != hwnd)
        return false;
    if (mCompositionContext.focusObject.isNull())
        return false;

    mEndCompositionRecursionGuard = true;

    imeCancelConversion(mCompositionContext.hwnd);
    if (mCompositionContext.isComposing) {
        QInputMethodEvent event;
        QCoreApplication::sendEvent(mCompositionContext.focusObject, &event);
    }
    doneContext();

    mEndCompositionRecursionGuard = false;
    return true;
}

void QOS2InputContext::initContext(HWND hwnd, QObject *focusObject)
{
    if (mCompositionContext.hwnd)
        doneContext();
    mCompositionContext.hwnd = hwnd;
    mCompositionContext.focusObject = focusObject;
    mCompositionContext.isComposing = false;
    mCompositionContext.position = 0;

    // Create a hidden cursor which will be kept at the cursor position
    // (some IMEs use it to place their windows).
    mCursorCreated = WinCreateCursor(hwnd, 0, 0, 1, 1, CURSOR_SOLID, NULL);
    if (mCursorCreated)
        WinShowCursor(hwnd, FALSE);
}

void QOS2InputContext::doneContext()
{
    if (!mCompositionContext.hwnd)
        return;
    if (mCursorCreated) {
        WinDestroyCursor(mCompositionContext.hwnd);
        mCursorCreated = false;
    }
    mCompositionContext.hwnd = NULLHANDLE;
    mCompositionContext.composition.clear();
    mCompositionContext.position = 0;
    mCompositionContext.isComposing = false;
    mCompositionContext.focusObject = nullptr;
}

QT_END_NAMESPACE

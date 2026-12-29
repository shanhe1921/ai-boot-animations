// SPDX-License-Identifier: GPL-3.0-only
#include <windows.h>
#include <unknwn.h>
#include <DispatcherQueue.h>
#include <roapi.h>
#include <windows.ui.composition.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#if __has_include(<winrt/Windows.Foundation.Numerics.h>)
#include <winrt/Windows.Foundation.Numerics.h>
#endif
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Media.Core.h>
#include <winrt/Windows.Media.Editing.h>
#include <winrt/Windows.Media.MediaProperties.h>
#include <winrt/Windows.Media.Playback.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Composition.h>
#include <winrt/Windows.UI.Composition.Desktop.h>

#include "../platform.h"
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QGraphicsDropShadowEffect>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <algorithm>
#include <chrono>
#include <mutex>

namespace boot {
namespace {
using namespace winrt::Windows;
using namespace winrt::Windows::UI::Composition;
using Storage::StorageFile;
using Media::Playback::MediaPlayer;
using Media::Playback::MediaPlayerSurface;

struct Apartment {
    explicit Apartment(RO_INIT_TYPE kind) { winrt::check_hresult(RoInitialize(kind)); }
    ~Apartment() { RoUninitialize(); }
};

// The Qt GUI thread owns the message loop. A dispatcher is shared across all
// video windows; never shut down a queue installed by another component.
class GuiRuntime final : public QObject {
public:
    GuiRuntime() : QObject(QCoreApplication::instance()) {
        if (!System::DispatcherQueue::GetForCurrentThread()) {
            DispatcherQueueOptions options{sizeof(DispatcherQueueOptions), DQTYPE_THREAD_CURRENT,
                                           DQTAT_COM_NONE};
            winrt::check_hresult(CreateDispatcherQueueController(options,
                reinterpret_cast<ABI::Windows::System::IDispatcherQueueController **>(
                    winrt::put_abi(queue_))));
        }
    }
    ~GuiRuntime() override {
        if (queue_) {
            try { queue_.ShutdownQueueAsync(); } catch (const winrt::hresult_error &) {}
        }
    }
private:
    Apartment apartment_{RO_INIT_SINGLETHREADED};
    System::DispatcherQueueController queue_{nullptr};
};

LRESULT CALLBACK videoWindowProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (msg == WM_NCDESTROY) {
        auto handle = reinterpret_cast<HWND *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (handle) *handle = nullptr;
    }
    return DefWindowProcW(hwnd, msg, w, l);
}

bool createVideoWindow(HWND &handle, QWidget *host) {
    WNDCLASSW cls{};
    cls.lpfnWndProc = videoWindowProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = L"BootAnimationVideo";
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    const DWORD style = host ? WS_CHILD | WS_CLIPSIBLINGS : WS_POPUP;
    const DWORD flags = host ? WS_EX_NOREDIRECTIONBITMAP
        : WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT;
    auto parent = host ? reinterpret_cast<HWND>(host->winId()) : nullptr;
    handle = CreateWindowExW(flags, cls.lpszClassName, L"", style, 0, 0, 1, 1,
                             parent, nullptr, cls.hInstance, nullptr);
    if (!handle) return false;
    SetWindowLongPtrW(handle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&handle));
    return true;
}

HWND aboveOwner(HWND owner, HWND window) {
    auto previous = owner ? GetWindow(owner, GW_HWNDPREV) : nullptr;
    if (previous == window) previous = GetWindow(window, GW_HWNDPREV);
    if (previous && (GetWindowLongPtrW(previous, GWL_EXSTYLE) & WS_EX_TOPMOST)) return HWND_TOP;
    return previous;
}

class WindowsVideo;

// MediaPlayer events may race teardown on a worker thread. Post through a
// guarded QObject context so queued deliveries also expire with this surface.
struct Delivery {
    std::mutex mutex;
    WindowsVideo *sink = nullptr;
    void post(std::function<void(WindowsVideo &)> task);
};

class WindowsVideo final : public QObject, public Surface {
public:
    WindowsVideo(Callbacks callbacks, QWidget *host)
        : callbacks_(std::move(callbacks)), host_(host), embedded_(host != nullptr) {
        delivery_->sink = this;
    }

    bool load(const QString &file, bool loop) {
        if (!createVideoWindow(window_, host_)) return false;
        if (embedded_) {
            host_->installEventFilter(this);
            resizePreview();
        } else if (!SetLayeredWindowAttributes(window_, 0, opacity_, LWA_ALPHA)) {
            return false;
        }
        compositor_ = Compositor();
        attachTarget();
        player_ = MediaPlayer();
        player_.AutoPlay(false);
        player_.CommandManager().IsEnabled(false);
        player_.IsLoopingEnabled(loop);
        player_.IsMuted(true);
        player_.MediaOpened([d = delivery_](auto const &, auto const &) {
            d->post([](WindowsVideo &v) { v.opened(); });
        });
        player_.MediaFailed([d = delivery_](auto const &, auto const &) {
            d->post([](WindowsVideo &v) { v.fail(); });
        });
        if (!loop) player_.MediaEnded([d = delivery_](auto const &, auto const &) {
            d->post([](WindowsVideo &v) {
                if (v.finished_) return;
                v.finished_ = true;
                const auto callback = v.callbacks_.ended;
                if (callback) callback();
            });
        });
        file_ = StorageFile::GetFileFromPathAsync(QDir::toNativeSeparators(file).toStdWString());
        file_.Completed([d = delivery_](auto const &, Foundation::AsyncStatus status) {
            d->post([status](WindowsVideo &v) {
                if (v.finished_) return;
                if (status != Foundation::AsyncStatus::Completed) {
                    v.fail();
                    return;
                }
                auto source = Media::Core::MediaSource::CreateFromStorageFile(v.file_.GetResults());
                v.file_ = nullptr;
                v.player_.Source(source);
            });
        });
        QTimer::singleShot(15000, this, [this] { if (!ready_) fail(); });
        return true;
    }

    ~WindowsVideo() override {
        finished_ = true;
        {
            std::lock_guard lock(delivery_->mutex);
            delivery_->sink = nullptr;
        }
        if (host_) host_->removeEventFilter(this);
        skip_.reset();
        caption_.reset();
        if (file_) {
            try { file_.Cancel(); } catch (const winrt::hresult_error &) {}
        }
        if (target_) {
            try { target_.Close(); } catch (const winrt::hresult_error &) {}
        }
        if (surface_) {
            try { surface_.Close(); } catch (const winrt::hresult_error &) {}
        }
        if (player_) {
            try { player_.Close(); } catch (const winrt::hresult_error &) {}
        }
        if (window_) DestroyWindow(window_);
    }

    void place(const Window &w) override {
        if (embedded_ || !w.id || !w.bounds.isValid()) return;
        auto owner = reinterpret_cast<HWND>(w.id);
        if (!window_) {
            // Closing the last window can destroy owned popups while the
            // application keeps running in the tray. Reuse the playback clock.
            if (!restoreWindow()) {
                queueFailure();
                return;
            }
        }
        if (owner_ == owner && bounds_ == w.bounds) return;
        const bool reorder = owner_ != owner && visible_;
        if (owner_ != owner) {
            SetWindowLongPtrW(window_, GWLP_HWNDPARENT, LONG_PTR(owner));
            owner_ = owner;
        }
        bounds_ = w.bounds;
        SetWindowPos(window_, reorder ? aboveOwner(owner_, window_) : nullptr,
                     bounds_.x(), bounds_.y(), bounds_.width(), bounds_.height(),
                     (reorder ? 0 : SWP_NOZORDER) | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        positionControls();
    }

    void show(bool visible) override {
        if (!window_ || (visible_ == visible && (!visible || embedded_ || IsWindowVisible(window_)))) return;
        visible_ = visible;
        if (!visible) {
            if (skip_) skip_->hide();
            if (caption_) caption_->hide();
            ShowWindow(window_, SW_HIDE);
            return;
        }
        if (embedded_) {
            resizePreview();
            ShowWindow(window_, SW_SHOWNOACTIVATE);
            return;
        }
        // Insert just above the target, never globally topmost.
        SetWindowPos(window_, aboveOwner(owner_, window_), 0, 0, 0, 0,
                     SWP_SHOWWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        positionControls();
    }

    void setOpacity(double opacity) override {
        const auto alpha = BYTE(qRound(std::clamp(opacity, 0., 1.) * 255));
        if (embedded_ || opacity_ == alpha) return;
        opacity_ = alpha;
        SetLayeredWindowAttributes(window_, 0, alpha, LWA_ALPHA);
    }

    void setVolume(double volume) override {
        if (embedded_ || finished_) return;
        try {
            player_.Volume(std::clamp(volume, 0., 1.));
            player_.IsMuted(volume <= 0);
        } catch (const winrt::hresult_error &) { queueFailure(); }
    }

    void setPlaying(bool playing) override {
        if (finished_ || playing_ == playing) return;
        playing_ = playing;
        if (!ready_) return;
        try {
            if (playing_) player_.Play();
            else player_.Pause();
        } catch (const winrt::hresult_error &) { queueFailure(); }
    }

    double seconds() const override {
        if (!ready_) return 0;
        try {
            return std::chrono::duration<double>(player_.PlaybackSession().Position()).count();
        } catch (const winrt::hresult_error &) { return 0; }
    }
    double duration() const override { return duration_; }

    void setInteractive(bool intro) override {
        if (embedded_ || interactive_ == intro) return;
        interactive_ = intro;
        const auto style = GetWindowLongPtrW(window_, GWL_EXSTYLE);
        SetWindowLongPtrW(window_, GWL_EXSTYLE,
                          intro ? style & ~LONG_PTR(WS_EX_TRANSPARENT) : style | WS_EX_TRANSPARENT);
        if (!intro) {
            skip_.reset();
            return;
        }
        skip_ = std::make_unique<QPushButton>(QStringLiteral("跳过 ›"));
        prepareControl(*skip_, false);
        skip_->setCursor(Qt::PointingHandCursor);
        skip_->setStyleSheet("QPushButton { background: rgba(0,0,0,125); color: white; "
                             "border: 1px solid rgba(255,255,255,95); border-radius: 14px; }");
        connect(skip_.get(), &QPushButton::clicked, this, [this] {
            if (interactive_ && !finished_) {
                const auto callback = callbacks_.skip;
                if (callback) callback();
            }
        }, Qt::QueuedConnection);
        positionControls();
    }

    void subtitle(const QString &text, double alpha, double widthRatio) override {
        if (embedded_) return;
        if (text.isEmpty() || alpha <= 0) {
            if (caption_) caption_->hide();
            captionAlpha_ = 0;
            return;
        }
        if (!caption_) {
            caption_ = std::make_unique<QLabel>();
            prepareControl(*caption_, true);
            caption_->setTextFormat(Qt::PlainText);
            caption_->setAlignment(Qt::AlignCenter);
            caption_->setStyleSheet("color: white; background: transparent;");
            auto shadow = new QGraphicsDropShadowEffect(caption_.get());
            shadow->setOffset(0, 1);
            shadow->setColor(Qt::black);
            shadow->setBlurRadius(6);
            caption_->setGraphicsEffect(shadow);
        }
        if (captionAlpha_ != alpha) {
            caption_->setWindowOpacity(std::clamp(alpha, 0., 1.));
            captionAlpha_ = alpha;
        }
        if (caption_->text() == text && widthRatio_ == widthRatio && caption_->isVisible()) return;
        caption_->setText(text);
        widthRatio_ = widthRatio;
        positionControls();
    }

    void fail() {
        if (finished_) return;
        finished_ = true;
        const auto callback = callbacks_.failed;
        if (callback) callback();
    }

private:
    void queueFailure() { delivery_->post([](WindowsVideo &v) { v.fail(); }); }

    void attachTarget() {
        namespace abi = ABI::Windows::UI::Composition::Desktop;
        auto interop = compositor_.as<abi::ICompositorDesktopInterop>();
        winrt::check_hresult(interop->CreateDesktopWindowTarget(window_, true,
            reinterpret_cast<abi::IDesktopWindowTarget **>(winrt::put_abi(target_))));
        if (visual_) target_.Root(visual_);
    }

    bool restoreWindow() {
        if (!createVideoWindow(window_, nullptr) ||
            !SetLayeredWindowAttributes(window_, 0, opacity_, LWA_ALPHA)) return false;
        owner_ = nullptr;
        visible_ = false;
        skip_.reset();
        caption_.reset();
        if (interactive_) {
            interactive_ = false;
            setInteractive(true);
        }
        if (target_) {
            try { target_.Close(); } catch (const winrt::hresult_error &) {}
            target_ = nullptr;
        }
        try {
            attachTarget();
            return true;
        } catch (const winrt::hresult_error &) { return false; }
    }

    void opened() {
        if (finished_ || surface_) return;
        auto session = player_.PlaybackSession();
        const QSize natural(int(session.NaturalVideoWidth()), int(session.NaturalVideoHeight()));
        duration_ = std::chrono::duration<double>(session.NaturalDuration()).count();
        if (natural.isEmpty() || duration_ <= 0) {
            fail();
            return;
        }
        // Keep the GPU surface in source aspect ratio. The compositor handles
        // live resizing without recreating the player or copying pixels to Qt.
        QSize size = natural;
        if (bounds_.isValid()) {
            const auto fit = embedded_ ? Qt::KeepAspectRatio : Qt::KeepAspectRatioByExpanding;
            const QSize display = natural.scaled(bounds_.size(), fit);
            if (!display.isEmpty() && display.width() < size.width()) size = display;
        }
        player_.SetSurfaceSize({float(std::max(2, size.width() & ~1)),
                                float(std::max(2, size.height() & ~1))});
        surface_ = player_.GetSurface(compositor_);
        auto brush = compositor_.CreateSurfaceBrush(surface_.CompositionSurface());
        brush.Stretch(embedded_ ? CompositionStretch::Uniform : CompositionStretch::UniformToFill);
        visual_ = compositor_.CreateSpriteVisual();
        visual_.RelativeSizeAdjustment({1.0f, 1.0f});
        visual_.Brush(brush);
        if (window_) target_.Root(visual_);

        // MediaOpened only confirms that the source opened. Prime the first
        // frame on the bound surface while paused, including preloaded loops.
        player_.Pause();
        if (session.CanSeek() && duration_ > .001) {
            seek_ = session.SeekCompleted([d = delivery_](auto const &, auto const &) {
                d->post([](WindowsVideo &v) { v.commitFrame(); });
            });
            // A nonzero position inside the first frame forces an actual seek.
            session.Position(std::chrono::milliseconds(1));
        } else {
            player_.StepForwardOneFrame();
            commitFrame();
        }
    }

    void commitFrame() {
        if (finished_ || ready_ || commit_) return;
        if (seek_.value) {
            player_.PlaybackSession().SeekCompleted(seek_);
            seek_ = {};
        }
        commit_ = compositor_.RequestCommitAsync();
        commit_.Completed([d = delivery_](auto const &, Foundation::AsyncStatus status) {
            d->post([status](WindowsVideo &v) {
                if (status == Foundation::AsyncStatus::Completed) v.present();
                else v.fail();
            });
        });
    }

    void present() {
        if (finished_ || ready_) return;
        commit_ = nullptr;
        ready_ = true;
        if (playing_) player_.Play();
        const auto callback = callbacks_.ready;
        if (callback) callback();
    }

    bool eventFilter(QObject *object, QEvent *event) override {
        if (object == host_.data() && (event->type() == QEvent::Resize || event->type() == QEvent::Show ||
                                       event->type() == QEvent::DevicePixelRatioChange))
            resizePreview();
        return false;
    }

    void resizePreview() {
        if (!host_) return;
        RECT client{};
        GetClientRect(reinterpret_cast<HWND>(host_->winId()), &client);
        QRect rect(0, 0, client.right, client.bottom);
        if (rect == bounds_) return;
        bounds_ = rect;
        SetWindowPos(window_, HWND_TOP, 0, 0, rect.width(), rect.height(), SWP_NOACTIVATE);
    }

    static void prepareControl(QWidget &widget, bool transparent) {
        Qt::WindowFlags flags = Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus;
        if (transparent) flags |= Qt::WindowTransparentForInput;
        widget.setWindowFlags(flags);
        widget.setAttribute(Qt::WA_ShowWithoutActivating);
        widget.setAttribute(Qt::WA_TranslucentBackground);
        widget.setAttribute(Qt::WA_QuitOnClose, false);
    }

    void positionControls() {
        if (!window_ || !visible_ || !bounds_.isValid() || (!skip_ && !caption_)) return;
        const double ratio = std::max(1., GetDpiForWindow(window_) / 96.);
        auto position = [this](QWidget &widget, int x, int y, int width, int height) {
            const auto handle = reinterpret_cast<HWND>(widget.winId());
            const bool first = !widget.isVisible();
            if (first) {
                SetWindowPos(handle, nullptr, x, y, width, height, SWP_NOACTIVATE | SWP_NOZORDER);
                widget.show();
                SetWindowLongPtrW(handle, GWLP_HWNDPARENT, LONG_PTR(window_));
            }
            SetWindowPos(handle, first ? aboveOwner(window_, handle) : nullptr, x, y, width, height,
                         SWP_NOACTIVATE | SWP_NOOWNERZORDER | (first ? 0 : SWP_NOZORDER));
        };
        if (skip_) {
            position(*skip_, bounds_.right() + 1 - qRound(90 * ratio),
                     bounds_.top() + qRound(44 * ratio), qRound(72 * ratio), qRound(28 * ratio));
        }
        if (!caption_ || captionAlpha_ <= 0) return;
        static const auto family = [] {
            const int id = QFontDatabase::addApplicationFont(
                QCoreApplication::applicationDirPath() + "/assets/LibreBodoni-Italic.ttf");
            return QFontDatabase::applicationFontFamilies(id).value(0, "Georgia");
        }();
        QFont font(family);
        font.setItalic(true);
        const int size = qRound(std::min(bounds_.width() * widthRatio_ / 15.5,
                                         bounds_.height() * .09) / ratio);
        font.setPixelSize(std::max(12, size));
        caption_->setFont(font);
        const int height = qRound((QFontMetrics(font).height() + 16) * ratio);
        position(*caption_, bounds_.left(), bounds_.bottom() - qRound(bounds_.height() * .15)
                 - height / 2, bounds_.width(), height);
    }

    Callbacks callbacks_;
    QPointer<QWidget> host_;
    bool embedded_;
    std::shared_ptr<Delivery> delivery_ = std::make_shared<Delivery>();
    HWND window_ = nullptr, owner_ = nullptr;
    QRect bounds_;
    Compositor compositor_{nullptr};
    Desktop::DesktopWindowTarget target_{nullptr};
    SpriteVisual visual_{nullptr};
    MediaPlayer player_{nullptr};
    MediaPlayerSurface surface_{nullptr};
    Foundation::IAsyncOperation<StorageFile> file_{nullptr};
    winrt::event_token seek_{};
    Foundation::IAsyncAction commit_{nullptr};
    bool ready_ = false, finished_ = false, playing_ = false;
    bool visible_ = false, interactive_ = false;
    BYTE opacity_ = 255;
    double duration_ = 0, widthRatio_ = .6, captionAlpha_ = 0;
    std::unique_ptr<QPushButton> skip_;
    std::unique_ptr<QLabel> caption_;
};

void Delivery::post(std::function<void(WindowsVideo &)> task) {
    std::lock_guard lock(mutex);
    if (!sink) return;
    QMetaObject::invokeMethod(sink, [target = sink, task = std::move(task)] {
        try { task(*target); } catch (const winrt::hresult_error &) { target->fail(); }
    }, Qt::QueuedConnection);
}
} // namespace

std::unique_ptr<Surface> openVideo(const QString &file, bool loop, Callbacks callbacks, QWidget *host) {
    try {
        static QPointer<GuiRuntime> runtime;
        if (!runtime) runtime = new GuiRuntime;
        auto video = std::make_unique<WindowsVideo>(std::move(callbacks), host);
        if (video->load(file, loop)) return video;
    } catch (const winrt::hresult_error &) {}
    return {};
}

QImage poster(const QString &file, QSize maximumSize) {
    if (maximumSize.isEmpty()) return {};
    try {
        // This synchronous bridge is used only in a QtConcurrent worker.
        Apartment apartment(RO_INIT_MULTITHREADED);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        const auto awaitResult = [deadline](auto operation) {
            auto left = std::chrono::duration_cast<Foundation::TimeSpan>(
                deadline - std::chrono::steady_clock::now());
            if (left.count() <= 0 || operation.wait_for(left) == Foundation::AsyncStatus::Started) {
                operation.Cancel();
                winrt::throw_hresult(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
            }
            // C++/WinRT allows only one waiter per operation.
            return operation.GetResults();
        };
        auto storage = awaitResult(StorageFile::GetFileFromPathAsync(
            QDir::toNativeSeparators(file).toStdWString()));
        auto clip = awaitResult(Media::Editing::MediaClip::CreateFromFileAsync(storage));
        const auto properties = clip.GetVideoEncodingProperties();
        if (!properties || !properties.Width() || !properties.Height() ||
            clip.OriginalDuration().count() <= 0) return {};
        QSize size(int(properties.Width()), int(properties.Height()));
        size.scale(maximumSize, Qt::KeepAspectRatio);
        if (size.isEmpty()) return {};
        Media::Editing::MediaComposition composition;
        composition.Clips().Append(clip);
        const auto at = std::min(clip.OriginalDuration() / 6,
                                 Foundation::TimeSpan(std::chrono::seconds(1)));
        auto stream = awaitResult(composition.GetThumbnailAsync(at, size.width(), size.height(),
            Media::Editing::VideoFramePrecision::NearestKeyFrame));
        using namespace Graphics::Imaging;
        auto decoder = awaitResult(BitmapDecoder::CreateAsync(stream));
        auto pixels = awaitResult(decoder.GetPixelDataAsync(BitmapPixelFormat::Bgra8, BitmapAlphaMode::Ignore,
            BitmapTransform(), ExifOrientationMode::RespectExifOrientation,
            ColorManagementMode::DoNotColorManage)).DetachPixelData();
        const int width = int(decoder.OrientedPixelWidth()), height = int(decoder.OrientedPixelHeight());
        if (width <= 0 || height <= 0 || qint64(width) * height * 4 != pixels.size()) return {};
        return QImage(pixels.data(), width, height, QImage::Format_RGB32).copy();
    } catch (const winrt::hresult_error &) { return {}; }
}
} // namespace boot

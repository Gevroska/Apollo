/**
 * @file src/system_tray.cpp
 * @brief Definitions for the system tray icon and notification system.
 */
// macros
#if defined SUNSHINE_TRAY && SUNSHINE_TRAY >= 1

  #if defined(_WIN32)
    #define WIN32_LEAN_AND_MEAN
    #include <windows.h>
    #include <accctrl.h>
    #include <aclapi.h>
    #include <shellapi.h>
    #include "platform/windows/utils.h"
    #define TRAY_ICON WEB_DIR "images/apollo.ico"
    #define TRAY_ICON_PLAYING WEB_DIR "images/apollo-playing.ico"
    #define TRAY_ICON_PAUSING WEB_DIR "images/apollo-pausing.ico"
    #define TRAY_ICON_LOCKED WEB_DIR "images/apollo-locked.ico"
  #elif defined(__linux__) || defined(linux) || defined(__linux)
    #include <libnotify/notify.h>
    #define TRAY_ICON SUNSHINE_TRAY_PREFIX "-tray"
    #define TRAY_ICON_PLAYING SUNSHINE_TRAY_PREFIX "-playing"
    #define TRAY_ICON_PAUSING SUNSHINE_TRAY_PREFIX "-pausing"
    #define TRAY_ICON_LOCKED SUNSHINE_TRAY_PREFIX "-locked"
  #elif defined(__APPLE__) || defined(__MACH__)
    #define TRAY_ICON WEB_DIR "images/logo-apollo-16.png"
    #define TRAY_ICON_PLAYING WEB_DIR "images/apollo-playing-16.png"
    #define TRAY_ICON_PAUSING WEB_DIR "images/apollo-pausing-16.png"
    #define TRAY_ICON_LOCKED WEB_DIR "images/apollo-locked-16.png"
    #include <dispatch/dispatch.h>
  #endif

  #define TRAY_MSG_NO_APP_RUNNING "Reload Apps"

  #ifndef BOOST_PROCESS_VERSION
    #define BOOST_PROCESS_VERSION 1
  #endif

  // standard includes
  #include <algorithm>
  #include <chrono>
  #include <csignal>
  #include <cwchar>
  #include <deque>
  #include <mutex>
  #include <string>
  #include <thread>

  // lib includes
  #include <boost/filesystem.hpp>
  #include <boost/process/v1/environment.hpp>
  #include <tray/src/tray.h>

  // local includes
  #include "config.h"
  #include "confighttp.h"
  #include "display_device.h"
  #include "logging.h"
  #include "platform/common.h"
  #include "process.h"
  #include "network.h"
  #include "src/entry_handler.h"

using namespace std::literals;

// system_tray namespace
namespace system_tray {
  static std::atomic<bool> tray_initialized = false;

  struct pairing_notification {
    std::string path;
    std::string source;
  };

  #ifdef _WIN32
  static constexpr UINT show_pairing_notifications = WM_APP + 1;
  static constexpr UINT pairing_notification_event = WM_APP + 2;
  static constexpr size_t max_pairing_notifications = 32;
  static std::mutex pairing_notifications_mutex;
  static HWND pairing_notification_window = nullptr;
  static DWORD tray_thread_id = 0;
  static std::atomic<bool> tray_stopping = false;
  static std::thread tray_thread;
  static std::deque<pairing_notification> queued_pairing_notifications;

  struct displayed_pairing_notification {
    UINT id;
    std::string path;
    std::chrono::steady_clock::time_point created;
  };

  // The tray thread owns the displayed notifications. Each shell icon ID keeps
  // its original request even when Windows queues multiple clicks or balloons.
  static std::deque<displayed_pairing_notification> displayed_pairing_notifications;
  static UINT next_notification_id = 1;
  static HICON pairing_notification_icon = nullptr;
  static bool owns_pairing_icon = false;

  static NOTIFYICONDATAW pairing_icon(HWND window, UINT id) {
    NOTIFYICONDATAW icon {};
    icon.cbSize = sizeof(icon);
    icon.hWnd = window;
    icon.uID = id;
    return icon;
  }

  static void delete_pairing_icon(HWND window, UINT id) {
    auto icon = pairing_icon(window, id);
    Shell_NotifyIconW(NIM_DELETE, &icon);
  }

  static LRESULT CALLBACK pairing_notification_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
      case show_pairing_notifications: {
        std::deque<pairing_notification> notifications;
        {
          std::lock_guard lock {pairing_notifications_mutex};
          notifications.swap(queued_pairing_notifications);
        }
        QUERY_USER_NOTIFICATION_STATE state;
        if (SHQueryUserNotificationState(&state) != S_OK || state != QUNS_ACCEPTS_NOTIFICATIONS) return 0;
        for (auto &notification : notifications) {
          if (displayed_pairing_notifications.size() == max_pairing_notifications) {
            delete_pairing_icon(window, displayed_pairing_notifications.front().id);
            displayed_pairing_notifications.pop_front();
          }
          auto icon = pairing_icon(window, next_notification_id++);
          icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
          icon.uCallbackMessage = pairing_notification_event;
          icon.hIcon = pairing_notification_icon;
          wcscpy(icon.szTip, L"Apollo pairing request");
          if (!Shell_NotifyIconW(NIM_ADD, &icon)) continue;
          icon.uFlags = NIF_INFO;
          icon.dwInfoFlags = NIIF_INFO;
          wcscpy(icon.szInfoTitle, L"Incoming Pairing Request");
          const std::wstring source(notification.source.begin(), notification.source.end());
          swprintf(icon.szInfo, std::size(icon.szInfo), L"%ls\nClick to enter the PIN in Apollo.", source.c_str());
          if (!Shell_NotifyIconW(NIM_MODIFY, &icon)) {
            delete_pairing_icon(window, icon.uID);
            continue;
          }
          displayed_pairing_notifications.push_back({icon.uID, std::move(notification.path), std::chrono::steady_clock::now()});
        }
        return 0;
      }
      case pairing_notification_event: {
        const bool open_request = lparam == NIN_BALLOONUSERCLICK || lparam == WM_LBUTTONUP;
        if (open_request || lparam == NIN_BALLOONHIDE) {
          const auto entry = std::find_if(displayed_pairing_notifications.begin(), displayed_pairing_notifications.end(),
            [wparam](const auto &notification) { return notification.id == wparam; });
          if (entry != displayed_pairing_notifications.end()) {
            auto path = std::move(entry->path);
            delete_pairing_icon(window, entry->id);
            displayed_pairing_notifications.erase(entry);
            if (open_request) launch_ui_with_path(std::move(path));
          }
        }
        return 0;
      }
      case WM_TIMER:
        while (!displayed_pairing_notifications.empty() &&
               std::chrono::steady_clock::now() - displayed_pairing_notifications.front().created >= 3min) {
          delete_pairing_icon(window, displayed_pairing_notifications.front().id);
          displayed_pairing_notifications.pop_front();
        }
        return 0;
      case WM_DESTROY:
        for (const auto &notification : displayed_pairing_notifications) {
          delete_pairing_icon(window, notification.id);
        }
        displayed_pairing_notifications.clear();
        if (owns_pairing_icon) DestroyIcon(pairing_notification_icon);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
  }

  static HWND create_pairing_notification_window() {
    WNDCLASSW cls {};
    cls.lpfnWndProc = pairing_notification_proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"ApolloPairingNotifications";
    if (!RegisterClassW(&cls)) return nullptr;
    const auto window = CreateWindowExW(0, cls.lpszClassName, nullptr, 0, 0, 0, 0, 0, nullptr, nullptr, cls.hInstance, nullptr);
    if (!window) return nullptr;
    pairing_notification_icon = ExtractIconA(cls.hInstance, TRAY_ICON_LOCKED, 0);
    owns_pairing_icon = reinterpret_cast<UINT_PTR>(pairing_notification_icon) > 1;
    if (!owns_pairing_icon) {
      pairing_notification_icon = LoadIconW(nullptr, MAKEINTRESOURCEW(32516));
    }
    SetTimer(window, 1, 15000, nullptr);
    return window;
  }
  #endif

  void tray_open_ui_cb(struct tray_menu *item) {
    BOOST_LOG(info) << "Opening UI from system tray"sv;
    launch_ui();
  }

  void
  tray_force_stop_cb(struct tray_menu *item) {
    BOOST_LOG(info) << "Force stop from system tray"sv;
    proc::proc.terminate();
  }

  void tray_reset_display_device_config_cb(struct tray_menu *item) {
    BOOST_LOG(info) << "Resetting display device config from system tray"sv;

    std::ignore = display_device::reset_persistence();
  }

  void tray_restart_cb(struct tray_menu *item) {
    BOOST_LOG(info) << "Restarting from system tray"sv;

    proc::proc.terminate();
    platf::restart();
  }

  void tray_quit_cb(struct tray_menu *item) {
    BOOST_LOG(info) << "Quitting from system tray"sv;

    proc::proc.terminate();

  #ifdef _WIN32
    // If we're running in a service, return a special status to
    // tell it to terminate too, otherwise it will just respawn us.
    if (GetConsoleWindow() == NULL) {
      lifetime::exit_sunshine(ERROR_SHUTDOWN_IN_PROGRESS, true);
      return;
    }
  #endif

    lifetime::exit_sunshine(0, true);
  }

  // Tray menu
  static struct tray tray = {
    .icon = TRAY_ICON,
    .tooltip = PROJECT_NAME,
    .menu =
      (struct tray_menu[]) {
        // todo - use boost/locale to translate menu strings
        { .text = "Open Apollo", .cb = tray_open_ui_cb },
        { .text = "-" },
        // { .text = "-" },
        // { .text = "Donate",
        //   .submenu =
        //     (struct tray_menu[]) {
        //       { .text = "GitHub Sponsors", .cb = tray_donate_github_cb },
        //       { .text = "MEE6", .cb = tray_donate_mee6_cb },
        //       { .text = "Patreon", .cb = tray_donate_patreon_cb },
        //       { .text = "PayPal", .cb = tray_donate_paypal_cb },
        //       { .text = nullptr } } },
        // { .text = "-" },
        { .text = TRAY_MSG_NO_APP_RUNNING, .cb = tray_force_stop_cb },
  // Currently display device settings are only supported on Windows
  #ifdef _WIN32
        {.text = "Reset Display Device Config", .cb = tray_reset_display_device_config_cb},
  #endif
        {.text = "Restart", .cb = tray_restart_cb},
        {.text = "Quit", .cb = tray_quit_cb},
        {.text = nullptr}
      },
    .iconPathCount = 4,
    .allIconPaths = {TRAY_ICON, TRAY_ICON_LOCKED, TRAY_ICON_PLAYING, TRAY_ICON_PAUSING},
  };

  int system_tray() {
  #ifdef _WIN32
    // If we're running as SYSTEM, Explorer.exe will not have permission to open our thread handle
    // to monitor for thread termination. If Explorer fails to open our thread, our tray icon
    // will persist forever if we terminate unexpectedly. To avoid this, we will modify our thread
    // DACL to add an ACE that allows SYNCHRONIZE access to Everyone.
    {
      PACL old_dacl;
      PSECURITY_DESCRIPTOR sd;
      auto error = GetSecurityInfo(GetCurrentThread(), SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old_dacl, nullptr, &sd);
      if (error != ERROR_SUCCESS) {
        BOOST_LOG(warning) << "GetSecurityInfo() failed: "sv << error;
        return 1;
      }

      auto free_sd = util::fail_guard([sd]() {
        LocalFree(sd);
      });

      SID_IDENTIFIER_AUTHORITY sid_authority = SECURITY_WORLD_SID_AUTHORITY;
      PSID world_sid;
      if (!AllocateAndInitializeSid(&sid_authority, 1, SECURITY_WORLD_RID, 0, 0, 0, 0, 0, 0, 0, &world_sid)) {
        error = GetLastError();
        BOOST_LOG(warning) << "AllocateAndInitializeSid() failed: "sv << error;
        return 1;
      }

      auto free_sid = util::fail_guard([world_sid]() {
        FreeSid(world_sid);
      });

      EXPLICIT_ACCESS ea {};
      ea.grfAccessPermissions = SYNCHRONIZE;
      ea.grfAccessMode = GRANT_ACCESS;
      ea.grfInheritance = NO_INHERITANCE;
      ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
      ea.Trustee.ptstrName = (LPSTR) world_sid;

      PACL new_dacl;
      error = SetEntriesInAcl(1, &ea, old_dacl, &new_dacl);
      if (error != ERROR_SUCCESS) {
        BOOST_LOG(warning) << "SetEntriesInAcl() failed: "sv << error;
        return 1;
      }

      auto free_new_dacl = util::fail_guard([new_dacl]() {
        LocalFree(new_dacl);
      });

      error = SetSecurityInfo(GetCurrentThread(), SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, new_dacl, nullptr);
      if (error != ERROR_SUCCESS) {
        BOOST_LOG(warning) << "SetSecurityInfo() failed: "sv << error;
        return 1;
      }
    }

    // Wait for the shell to be initialized before registering the tray icon.
    // This ensures the tray icon works reliably after a logoff/logon cycle.
    while (GetShellWindow() == nullptr) {
      if (tray_stopping) return 0;
      Sleep(100);
    }
  #endif

    if (tray_init(&tray) < 0) {
      BOOST_LOG(warning) << "Failed to create system tray"sv;
      return 1;
    } else {
      BOOST_LOG(info) << "System tray created"sv;
    }

  #ifdef _WIN32
    {
      std::lock_guard lock {pairing_notifications_mutex};
      if (!tray_stopping) {
        MSG message;
        PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
        tray_thread_id = GetCurrentThreadId();
        pairing_notification_window = create_pairing_notification_window();
        tray_initialized = true;
      }
    }
    // Both the main tray icon and request-specific icons use this thread.
    MSG message;
    while (!tray_stopping && GetMessageW(&message, nullptr, 0, 0) > 0) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    HWND window;
    {
      std::lock_guard lock {pairing_notifications_mutex};
      window = pairing_notification_window;
      pairing_notification_window = nullptr;
      tray_thread_id = 0;
      queued_pairing_notifications.clear();
      tray_initialized = false;
    }
    if (window) DestroyWindow(window);
    tray_exit();
  #else
    tray_initialized = true;
    while (tray_loop(1) == 0) {
      BOOST_LOG(debug) << "System tray loop"sv;
    }
  #endif

    return 0;
  }

  void run_tray() {
    // create the system tray
  #if defined(__APPLE__) || defined(__MACH__)
    // macOS requires that UI elements be created on the main thread
    // creating tray using dispatch queue does not work, although the code doesn't actually throw any (visible) errors

    // dispatch_async(dispatch_get_main_queue(), ^{
    //   system_tray();
    // });

    BOOST_LOG(info) << "system_tray() is not yet implemented for this platform."sv;
  #else  // Windows, Linux
    // create tray in separate thread

  #ifdef _WIN32
    std::string tmp_str = "Open Apollo (" + config::nvhttp.sunshine_name + ":" + std::to_string(net::map_port(confighttp::PORT_HTTPS)) + ")";
    static const std::string title_str = utf8ToAcp(tmp_str);
  #else
    static const std::string title_str = "Open Apollo (" + config::nvhttp.sunshine_name + ":" + std::to_string(net::map_port(confighttp::PORT_HTTPS)) + ")";
  #endif
    tray.menu[0].text = title_str.c_str();

    if (config::sunshine.hide_tray_controls) {
      tray.menu[1].text = nullptr;
    }

    #ifdef _WIN32
    tray_thread = std::thread(system_tray);
    #else
    std::thread(system_tray).detach();
    #endif
  #endif
  }

  int end_tray() {
  #ifdef _WIN32
    {
      std::lock_guard lock {pairing_notifications_mutex};
      tray_stopping = true;
      tray_initialized = false;
      if (tray_thread_id) PostThreadMessageW(tray_thread_id, WM_QUIT, 0, 0);
    }
    if (tray_thread.joinable()) tray_thread.join();
  #else
    tray_initialized = false;
    tray_exit();
  #endif
    return 0;
  }

  void update_tray_playing(std::string app_name) {
    if (!tray_initialized) {
      return;
    }

    tray.notification_title = NULL;
    tray.notification_text = NULL;
    tray.notification_cb = NULL;
    tray.notification_icon = NULL;
    tray.icon = TRAY_ICON_PLAYING;

    tray_update(&tray);
    tray.icon = TRAY_ICON_PLAYING;
    tray.notification_title = "App launched";
    char msg[256];
    static char force_close_msg[256];
    snprintf(msg, std::size(msg), "%s launched.", app_name.c_str());
    snprintf(force_close_msg, std::size(force_close_msg), "Force close [%s]", app_name.c_str());
  #ifdef _WIN32
    strncpy(msg, utf8ToAcp(msg).c_str(), std::size(msg) - 1);
    strncpy(force_close_msg, utf8ToAcp(force_close_msg).c_str(), std::size(force_close_msg) - 1);
  #endif
    tray.notification_text = msg;
    tray.notification_icon = TRAY_ICON_PLAYING;
    tray.tooltip = PROJECT_NAME;
    tray.menu[2].text = force_close_msg;
    tray_update(&tray);
  }

  void update_tray_pausing(std::string app_name) {
    if (!tray_initialized) {
      return;
    }

    tray.notification_title = NULL;
    tray.notification_text = NULL;
    tray.notification_cb = NULL;
    tray.notification_icon = NULL;
    tray.icon = TRAY_ICON_PAUSING;
    tray_update(&tray);
    char msg[256];
    snprintf(msg, std::size(msg), "Streaming paused for %s", app_name.c_str());
  #ifdef _WIN32
    strncpy(msg, utf8ToAcp(msg).c_str(), std::size(msg) - 1);
  #endif
    tray.icon = TRAY_ICON_PAUSING;
    tray.notification_title = "Stream Paused";
    tray.notification_text = msg;
    tray.notification_icon = TRAY_ICON_PAUSING;
    tray.tooltip = PROJECT_NAME;
    tray_update(&tray);
  }

  void update_tray_stopped(std::string app_name) {
    if (!tray_initialized) {
      return;
    }

    tray.notification_title = NULL;
    tray.notification_text = NULL;
    tray.notification_cb = NULL;
    tray.notification_icon = NULL;
    tray.icon = TRAY_ICON;
    tray_update(&tray);
    char msg[256];
    snprintf(msg, std::size(msg), "Streaming stopped for %s", app_name.c_str());
  #ifdef _WIN32
    strncpy(msg, utf8ToAcp(msg).c_str(), std::size(msg) - 1);
  #endif
    tray.icon = TRAY_ICON;
    tray.notification_icon = TRAY_ICON;
    tray.notification_title = "Application Stopped";
    tray.notification_text = msg;
    tray.tooltip = PROJECT_NAME;
    tray.menu[2].text = TRAY_MSG_NO_APP_RUNNING;
    tray_update(&tray);
  }

  void
  update_tray_launch_error(std::string app_name, int exit_code) {
    if (!tray_initialized) {
      return;
    }

    tray.notification_title = NULL;
    tray.notification_text = NULL;
    tray.notification_cb = NULL;
    tray.notification_icon = NULL;
    tray.icon = TRAY_ICON;
    tray_update(&tray);
    char msg[256];
    snprintf(msg, std::size(msg), "Application %s exited too fast with code %d. Click here to terminate the stream.", app_name.c_str(), exit_code);
  #ifdef _WIN32
    strncpy(msg, utf8ToAcp(msg).c_str(), std::size(msg) - 1);
  #endif
    tray.icon = TRAY_ICON;
    tray.notification_icon = TRAY_ICON;
    tray.notification_title = "Launch Error";
    tray.notification_text = msg;
    tray.notification_cb = []() {
      BOOST_LOG(info) << "Force stop from notification"sv;
      proc::proc.terminate();
    };
    tray.tooltip = PROJECT_NAME;
    tray_update(&tray);
  }

  void update_tray_require_pin(const std::string &request_id, const std::string &source) {
    if (!tray_initialized) {
      return;
    }

    auto path = "/pin#PIN?request=" + request_id;
  #ifdef _WIN32
    std::lock_guard lock {pairing_notifications_mutex};
    if (!pairing_notification_window) return;
    if (queued_pairing_notifications.size() == max_pairing_notifications) {
      queued_pairing_notifications.pop_front();
    }
    queued_pairing_notifications.push_back({std::move(path), source});
    PostMessageW(pairing_notification_window, show_pairing_notifications, 0, 0);
  #elif defined(__linux__) || defined(linux) || defined(__linux)
    g_main_context_invoke_full(nullptr, G_PRIORITY_DEFAULT, [](gpointer data) -> gboolean {
      if (!tray_initialized || !notify_is_initted()) return G_SOURCE_REMOVE;
      const auto &request = *static_cast<pairing_notification *>(data);
      // Some notification daemons omit a dismissal event. Keep only the newest
      // pairing notification on this platform, including its original action.
      static NotifyNotification *current = nullptr;
      if (current) {
        notify_notification_close(current, nullptr);
        g_object_unref(current);
      }
      const auto text = request.source + "\nClick to enter the PIN in Apollo.";
      current = notify_notification_new("Incoming Pairing Request", text.c_str(), TRAY_ICON_LOCKED);
      notify_notification_add_action(current, "default", "Enter PIN", [](NotifyNotification *, char *, gpointer path) {
        launch_ui_with_path(*static_cast<std::string *>(path));
      }, new std::string(request.path), [](gpointer path) { delete static_cast<std::string *>(path); });
      notify_notification_show(current, nullptr);
      return G_SOURCE_REMOVE;
    }, new pairing_notification {std::move(path), source},
       [](gpointer data) { delete static_cast<pairing_notification *>(data); });
  #endif
  }

  void
  update_tray_paired(std::string device_name) {
    if (!tray_initialized) {
      return;
    }

    tray.notification_title = NULL;
    tray.notification_text = NULL;
    tray.notification_cb = NULL;
    tray.notification_icon = NULL;
    tray_update(&tray);
    char msg[256];
    snprintf(msg, std::size(msg), "Device %s paired Succesfully. Please make sure you have access to the device.", device_name.c_str());
  #ifdef _WIN32
    strncpy(msg, utf8ToAcp(msg).c_str(), std::size(msg) - 1);
  #endif
    tray.notification_title = "Device Paired Succesfully";
    tray.notification_text = msg;
    tray.notification_icon = TRAY_ICON;
    tray.tooltip = PROJECT_NAME;
    tray_update(&tray);
  }

  void
  update_tray_client_connected(std::string client_name) {
    if (!tray_initialized) {
      return;
    }

    tray.notification_title = NULL;
    tray.notification_text = NULL;
    tray.notification_cb = NULL;
    tray.notification_icon = NULL;
    tray.icon = TRAY_ICON;
    tray_update(&tray);
    char msg[256];
    snprintf(msg, std::size(msg), "%s has connected to the session.", client_name.c_str());
  #ifdef _WIN32
    strncpy(msg, utf8ToAcp(msg).c_str(), std::size(msg) - 1);
  #endif
    tray.notification_title = "Client Connected";
    tray.notification_text = msg;
    tray.notification_icon = TRAY_ICON;
    tray.tooltip = PROJECT_NAME;
    tray_update(&tray);
  }

}  // namespace system_tray

  #ifdef BOOST_PROCESS_VERSION
    #undef BOOST_PROCESS_VERSION 1
  #endif

#endif

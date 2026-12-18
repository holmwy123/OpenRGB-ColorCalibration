/*---------------------------------------------------------*\
| CalibrationEngine.h                                       |
|                                                           |
|   For every device that needs correcting, hides the real  |
|   device and registers a stand-in with the same zones,    |
|   LEDs and modes. Colors written to the stand-in are      |
|   corrected and passed on to the real device.             |
|                                                           |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <atomic>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <QObject>
#include <QTimer>
#include "OpenRGBPluginInterface.h"
#include "Calibration.h"

class CalibrationEngine : public QObject
{
    Q_OBJECT

public:
    struct DeviceInfo
    {
        std::string                 key;
        std::string                 name;
        std::string                 location;
        device_type                 type = DEVICE_TYPE_UNKNOWN;
        std::vector<std::string>    zones;
    };

    static constexpr int WHOLE_DEVICE = -1;

    explicit CalibrationEngine(OpenRGBPluginAPIInterface* api_ptr);
    ~CalibrationEngine() override;

    void                    Start();
    void                    Stop();

    std::vector<DeviceInfo> GetDevices() const          { return devices; }
    bool                    HasRemoteDevices() const    { return has_remote; }

    Calibration             GetCalibration(const std::string& key, int zone) const;
    bool                    HasZoneOverride(const std::string& key, int zone) const;
    bool                    IsCalibrated(const std::string& key) const;
    void                    SetCalibration(const std::string& key, int zone, const Calibration& calibration);
    void                    ResetCalibration(const std::string& key, int zone);
    int                     CopyToIdentical(const std::string& key);

    void                    SetTest(bool enabled, RGBColor color);
    bool                    IsTesting() const           { return testing; }
    void                    SetBypass(bool bypass);

    /*-----------------------------------------------------*\
    | Forwarded from the plugin interface, any thread       |
    \*-----------------------------------------------------*/
    void                    OnDeviceListUpdated();
    void                    OnProfileLoad(const nlohmann::json& data);
    nlohmann::json          OnProfileSave();

signals:
    void                    DevicesChanged();

private:
    struct DeviceCalibration
    {
        std::string                 name;
        Calibration                 whole;
        std::map<int, Calibration>  zones;

        bool IsIdentity() const;
    };

    /*-----------------------------------------------------*\
    | Uncorrected state of a device next to what was last   |
    | sent to it. Having both lets us recognize our own     |
    | corrected values when they come back (from a profile, |
    | a rescan, or the hardware) and not correct them twice |
    \*-----------------------------------------------------*/
    struct Snapshot
    {
        int                                 active_mode = -1;
        std::vector<RGBColor>               raw;
        std::vector<RGBColor>               sent;
        std::map<int, std::vector<RGBColor>> mode_raw;
        std::map<int, std::vector<RGBColor>> mode_sent;

        nlohmann::json  ToJson() const;
        static Snapshot FromJson(const nlohmann::json& j);
    };

    struct Link
    {
        CalibrationEngine*          engine  = nullptr;
        std::string                 key;
        DeviceInfo                  info;
        unsigned int                led_count = 0;

        /*-------------------------------------------------*\
        | io guards the device pointers and is held while   |
        | writing to the real device.                       |
        | data guards the buffers below. It is a leaf lock: |
        | never call into a controller while holding it.    |
        \*-------------------------------------------------*/
        std::mutex                  io;
        std::atomic<RGBControllerInterface*> real{nullptr};     /* null once the device is gone */
        RGBControllerInterface*     source  = nullptr;          /* same device, for its own callback only */
        RGBControllerInterface*     virt    = nullptr;

        std::mutex                  data;
        std::vector<CalibrationTable> tables;       /* [0] whole device, [n+1] zone n */
        std::vector<unsigned int>   led_table;
        std::vector<RGBColor>       sent;
        std::vector<RGBColor>       sent_before;
        std::map<int, std::vector<RGBColor>> mode_sent;

        /*-------------------------------------------------*\
        | Pending work for the link's own thread. OpenRGB's |
        | virtual device thread can drop an update that     |
        | arrives while the previous one is being written,  |
        | which leaves the last color of a fade stale.      |
        \*-------------------------------------------------*/
        std::thread                 worker;
        std::mutex                  work_mutex;
        std::condition_variable     work_ready;
        bool                        work_leds   = false;
        bool                        work_mode   = false;
        bool                        work_stop   = false;

        std::atomic<bool>           test_enter{false};
        std::atomic<bool>           rebuild{false};
    };

    typedef std::shared_ptr<Link> LinkPtr;

    OpenRGBPluginAPIInterface*          api;
    QTimer                              save_timer;
    bool                                running     = false;
    bool                                syncing     = false;
    bool                                has_remote  = false;
    std::atomic<bool>                   sync_queued{false};
    std::atomic<bool>                   testing{false};
    std::atomic<unsigned int>           test_color{0};
    bool                                bypass      = false;

    mutable std::mutex                  links_mutex;
    std::vector<LinkPtr>                links;

    std::vector<DeviceInfo>             devices;
    std::set<RGBControllerInterface*>   hidden;     /* real devices this plugin has hidden */
    std::map<std::string, DeviceCalibration> calibrations;
    std::set<std::string>               known;      /* every device key ever seen */

    std::mutex                          snapshots_mutex;
    std::map<std::string, Snapshot>     snapshots_session;
    std::map<std::string, Snapshot>     snapshots_profile;
    std::map<std::string, Snapshot>     snapshots_saved;

    std::vector<LinkPtr>                CopyLinks() const;
    LinkPtr                             FindLink(const std::string& key) const;

    std::vector<RGBControllerInterface*> ReadControllers() const;
    void                                QueueSync();
    void                                Sync();
    void                                DetachMissing();
    LinkPtr                             CreateLink(RGBControllerInterface* real, const DeviceInfo& info);
    void                                RemoveLink(const LinkPtr& link, bool restore);
    void                                UpdateTables(const LinkPtr& link);
    void                                Refresh(const LinkPtr& link);
    Snapshot                            TakeSnapshot(const LinkPtr& link);

    RGBController_Setup                 BuildSetup(RGBControllerInterface* source);
    static unsigned int                 CountLEDs(RGBControllerInterface* controller);
    static std::string                  StableLocation(const std::string& location);
    void                                AdoptMovedDevices(const std::vector<DeviceInfo>& found);

    void                                StartWorker(Link* link);
    void                                StopWorker(Link* link);
    void                                PushLEDs(Link* link);
    void                                PushMode(Link* link, bool save);
    void                                PushZoneMode(Link* link, int zone);
    void                                WriteTest(Link* link);
    void                                AdoptLEDs(Link* link, RGBControllerInterface* real);
    void                                AdoptMode(Link* link, RGBControllerInterface* real);
    static RGBColor                     CorrectLED(Link* link, unsigned int led, RGBColor color);

    static void                         RealCallback(void* arg, unsigned int reason, void* controller);
    static void                         VirtConfigureZone(void* arg, int zone);
    static void                         VirtCallback(void* arg, unsigned int reason, void* controller);
    static void                         VirtUpdateZoneMode(void* arg, int zone);
    static void                         VirtSaveMode(void* arg);

    QString                             FilePath() const;
    void                                LoadFile();
    void                                SaveFile();
};

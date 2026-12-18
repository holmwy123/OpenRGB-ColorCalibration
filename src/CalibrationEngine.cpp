/*---------------------------------------------------------*\
| CalibrationEngine.cpp                                     |
|                                                           |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "CalibrationEngine.h"
#include "ResourceManagerCallback.h"
#include <QCoreApplication>
#include <QFile>
#include <QSaveFile>
#include <QThread>
#include <chrono>
#include <cstdlib>
#include <iterator>

using nlohmann::json;

/*---------------------------------------------------------*\
| Set while this thread is writing to a real device, so the |
| update callback can tell our own writes from other        |
| software's. The callback runs on the thread that writes.  |
\*---------------------------------------------------------*/
static thread_local const void* writing_link = nullptr;

/*---------------------------------------------------------*\
| Set between a per-zone mode write and the general "mode   |
| updated" signal that follows it on the same thread        |
\*---------------------------------------------------------*/
static thread_local const void* zone_mode_link = nullptr;

namespace
{
    struct WritingScope
    {
        const void* previous;
        explicit WritingScope(const void* link) : previous(writing_link) { writing_link = link; }
        ~WritingScope() { writing_link = previous; }
    };
}

/*---------------------------------------------------------*\
| Small data types                                          |
\*---------------------------------------------------------*/
bool CalibrationEngine::DeviceCalibration::IsIdentity() const
{
    if(!whole.IsIdentity())
    {
        return false;
    }
    for(const auto& entry : zones)
    {
        if(!entry.second.IsIdentity())
        {
            return false;
        }
    }
    return true;
}

static json ColorMapToJson(const std::map<int, std::vector<RGBColor>>& colors)
{
    json j = json::object();
    for(const auto& entry : colors)
    {
        j[std::to_string(entry.first)] = entry.second;
    }
    return j;
}

static std::vector<RGBColor> ColorsFromJson(const json& j)
{
    std::vector<RGBColor> colors;
    if(j.is_array())
    {
        for(const json& value : j)
        {
            colors.push_back(value.is_number_integer() ? value.get<RGBColor>() : 0);
        }
    }
    return colors;
}

static std::map<int, std::vector<RGBColor>> ColorMapFromJson(const json& j)
{
    std::map<int, std::vector<RGBColor>> colors;
    if(j.is_object())
    {
        for(json::const_iterator it = j.begin(); it != j.end(); ++it)
        {
            colors[std::atoi(it.key().c_str())] = ColorsFromJson(it.value());
        }
    }
    return colors;
}

json CalibrationEngine::Snapshot::ToJson() const
{
    return {{"active_mode", active_mode}, {"raw", raw}, {"sent", sent},
            {"mode_raw", ColorMapToJson(mode_raw)}, {"mode_sent", ColorMapToJson(mode_sent)}};
}

CalibrationEngine::Snapshot CalibrationEngine::Snapshot::FromJson(const json& j)
{
    Snapshot s;
    if(j.is_object())
    {
        s.active_mode = (j.contains("active_mode") && j["active_mode"].is_number_integer()) ? j["active_mode"].get<int>() : -1;
        s.raw         = ColorsFromJson(j.value("raw",  json::array()));
        s.sent        = ColorsFromJson(j.value("sent", json::array()));
        s.mode_raw    = ColorMapFromJson(j.value("mode_raw",  json::object()));
        s.mode_sent   = ColorMapFromJson(j.value("mode_sent", json::object()));
    }
    return s;
}

/*---------------------------------------------------------*\
| Lifetime                                                  |
\*---------------------------------------------------------*/
CalibrationEngine::CalibrationEngine(OpenRGBPluginAPIInterface* api_ptr) : api(api_ptr)
{
    save_timer.setSingleShot(true);
    save_timer.setInterval(500);
    connect(&save_timer, &QTimer::timeout, this, [this]{ SaveFile(); });
}

CalibrationEngine::~CalibrationEngine()
{
    Stop();
}

void CalibrationEngine::Start()
{
    LoadFile();
    running = true;
    Sync();
}

void CalibrationEngine::Stop()
{
    if(!running)
    {
        return;
    }
    running = false;
    save_timer.stop();

    const bool was_testing = testing.exchange(false);

    for(const LinkPtr& link : CopyLinks())
    {
        StopWorker(link.get());

        /*-------------------------------------------------*\
        | Leave the real device showing the right colors    |
        \*-------------------------------------------------*/
        if(was_testing)
        {
            PushMode(link.get(), false);
            PushLEDs(link.get());
        }
        else
        {
            bool stale = false;
            {
                std::lock_guard<std::mutex> io(link->io);
                for(unsigned int i = 0; link->real && i < link->led_count && !stale; i++)
                {
                    stale = link->real.load()->GetColor(i) != CorrectLED(link.get(), i, link->virt->GetColor(i));
                }
            }
            if(stale)
            {
                PushLEDs(link.get());
            }
        }

        const Snapshot snapshot = TakeSnapshot(link);
        {
            std::lock_guard<std::mutex> lock(snapshots_mutex);
            snapshots_saved[link->key] = snapshot;
        }

        RGBControllerInterface* real;
        RGBControllerInterface* virt;
        {
            std::lock_guard<std::mutex> io(link->io);
            real       = link->real;
            virt       = link->virt;
            link->real = nullptr;
        }

        if(real)
        {
            real->UnregisterUpdateCallback(link.get());
            real->SetHidden(false);
        }

        virt->UnregisterUpdateCallback(link.get());
        api->UnregisterVirtualRGBController(virt);

        /*-------------------------------------------------*\
        | While OpenRGB is closing, its window may still    |
        | hold this controller, so it must not be deleted.  |
        | Wait out any callback in progress, then cut its   |
        | ties to this plugin, which is about to unload.    |
        \*-------------------------------------------------*/
        virt->UpdateSingleLED(0);

        RGBController_Setup setup = BuildSetup(virt);
        api->UpdateVirtualRGBController(virt, &setup);
        virt->UpdateSingleLED(0);

        std::lock_guard<std::mutex> io(link->io);
        link->virt = nullptr;
    }

    {
        std::lock_guard<std::mutex> lock(links_mutex);
        links.clear();
    }

    SaveFile();
}

/*---------------------------------------------------------*\
| Calibration data                                          |
\*---------------------------------------------------------*/
Calibration CalibrationEngine::GetCalibration(const std::string& key, int zone) const
{
    auto it = calibrations.find(key);
    if(it == calibrations.end())
    {
        return Calibration();
    }
    auto z = it->second.zones.find(zone);
    return (z == it->second.zones.end()) ? it->second.whole : z->second;
}

bool CalibrationEngine::HasZoneOverride(const std::string& key, int zone) const
{
    auto it = calibrations.find(key);
    return it != calibrations.end() && it->second.zones.count(zone) > 0;
}

bool CalibrationEngine::IsCalibrated(const std::string& key) const
{
    auto it = calibrations.find(key);
    return it != calibrations.end() && !it->second.IsIdentity();
}

void CalibrationEngine::SetCalibration(const std::string& key, int zone, const Calibration& calibration)
{
    DeviceCalibration& entry = calibrations[key];

    if(zone == WHOLE_DEVICE)
    {
        entry.whole = calibration;
    }
    else
    {
        entry.zones[zone] = calibration;
    }

    for(const DeviceInfo& device : devices)
    {
        if(device.key == key)
        {
            entry.name = device.name;
        }
    }

    LinkPtr link = FindLink(key);

    if(link)
    {
        UpdateTables(link);
        Refresh(link);
    }

    /*-----------------------------------------------------*\
    | A stand-in is needed from the first real correction.  |
    | It is not dropped here when a slider merely passes    |
    | through neutral, only on reset or after matching.     |
    \*-----------------------------------------------------*/
    if(!link && !entry.IsIdentity())
    {
        Sync();
    }

    save_timer.start();
}

void CalibrationEngine::ResetCalibration(const std::string& key, int zone)
{
    auto it = calibrations.find(key);

    if(it != calibrations.end())
    {
        if(zone == WHOLE_DEVICE)
        {
            calibrations.erase(it);
        }
        else
        {
            it->second.zones.erase(zone);
        }
    }

    LinkPtr link = FindLink(key);

    if(link)
    {
        UpdateTables(link);

        if(testing || IsCalibrated(key))
        {
            Refresh(link);
        }
        else
        {
            Sync();
        }
    }

    save_timer.start();
}

int CalibrationEngine::CopyToIdentical(const std::string& key)
{
    const DeviceInfo* source = nullptr;

    for(const DeviceInfo& device : devices)
    {
        if(device.key == key)
        {
            source = &device;
        }
    }

    auto it = calibrations.find(key);

    if(!source || it == calibrations.end())
    {
        return 0;
    }

    const DeviceCalibration copy = it->second;
    int                     count = 0;

    for(const DeviceInfo& device : devices)
    {
        if(device.key != key && device.name == source->name && device.zones == source->zones)
        {
            calibrations[device.key] = copy;
            count++;

            LinkPtr link = FindLink(device.key);
            if(link)
            {
                UpdateTables(link);
                Refresh(link);
            }
        }
    }

    if(count > 0)
    {
        Sync();
        save_timer.start();
    }

    return count;
}

void CalibrationEngine::SetBypass(bool new_bypass)
{
    bypass = new_bypass;

    for(const LinkPtr& link : CopyLinks())
    {
        UpdateTables(link);
        Refresh(link);
    }
}

void CalibrationEngine::SetTest(bool enabled, RGBColor color)
{
    test_color = color;

    if(enabled == testing)
    {
        if(enabled)
        {
            for(const LinkPtr& link : CopyLinks())
            {
                link->virt->UpdateLEDs();
            }
        }
        return;
    }

    testing = enabled;

    if(enabled)
    {
        /*-------------------------------------------------*\
        | Every device gets a stand-in while matching, so   |
        | all of them show the test color and all of them   |
        | go back to what they were doing afterwards        |
        \*-------------------------------------------------*/
        for(const LinkPtr& link : CopyLinks())
        {
            link->test_enter = true;
            link->virt->UpdateLEDs();
        }
        Sync();
    }
    else
    {
        Sync();

        for(const LinkPtr& link : CopyLinks())
        {
            link->test_enter = false;
            link->virt->SetActiveMode(link->virt->GetActiveMode());
            Refresh(link);
        }
    }
}

/*---------------------------------------------------------*\
| Device tracking                                           |
\*---------------------------------------------------------*/
std::vector<CalibrationEngine::LinkPtr> CalibrationEngine::CopyLinks() const
{
    std::lock_guard<std::mutex> lock(links_mutex);
    return links;
}

CalibrationEngine::LinkPtr CalibrationEngine::FindLink(const std::string& key) const
{
    for(const LinkPtr& link : CopyLinks())
    {
        if(link->key == key)
        {
            return link;
        }
    }
    return nullptr;
}

unsigned int CalibrationEngine::CountLEDs(RGBControllerInterface* controller)
{
    /*-----------------------------------------------------*\
    | Matches the size of the color buffer. GetLEDCount()   |
    | can differ for zones that are resizable for effects.  |
    \*-----------------------------------------------------*/
    unsigned int count = 0;
    for(unsigned int zone_idx = 0; zone_idx < controller->GetZoneCount(); zone_idx++)
    {
        count += controller->GetLEDsInZone(zone_idx);
    }
    return count;
}

std::string CalibrationEngine::StableLocation(const std::string& location)
{
    /*-----------------------------------------------------*\
    | USB paths change with the port and I2C bus numbers    |
    | can change between boots. Keep what stays the same.   |
    \*-----------------------------------------------------*/
    if(location.find("HID: ") == 0)
    {
        return "HID";
    }
    if(location.find("I2C: ") == 0)
    {
        const std::size_t comma = location.rfind(", ");
        if(comma != std::string::npos)
        {
            return "I2C, " + location.substr(comma + 2);
        }
    }
    return location;
}

void CalibrationEngine::OnDeviceListUpdated()
{
    /*-----------------------------------------------------*\
    | OpenRGB deletes removed devices as soon as every      |
    | listener has returned, so let go of them right here.  |
    | Everything else waits for the UI thread.              |
    \*-----------------------------------------------------*/
    DetachMissing();
    QueueSync();
}

void CalibrationEngine::QueueSync()
{
    if(!sync_queued.exchange(true))
    {
        QMetaObject::invokeMethod(this, [this]{ sync_queued = false; Sync(); }, Qt::QueuedConnection);
    }
}

std::vector<RGBControllerInterface*> CalibrationEngine::ReadControllers() const
{
    /*-----------------------------------------------------*\
    | OpenRGB empties and refills this list without giving  |
    | plugins a lock for it. Reading it halfway would look  |
    | like devices were unplugged, so only trust a list     |
    | that stays the same for a moment.                     |
    \*-----------------------------------------------------*/
    std::vector<RGBControllerInterface*> list = api->GetRGBControllers();

    for(int attempt = 0; attempt < 100; attempt++)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        std::vector<RGBControllerInterface*> again = api->GetRGBControllers();

        if(again == list)
        {
            break;
        }
        list.swap(again);
    }

    return list;
}

void CalibrationEngine::DetachMissing()
{
    const std::vector<RGBControllerInterface*> present = ReadControllers();

    for(const LinkPtr& link : CopyLinks())
    {
        std::lock_guard<std::mutex> io(link->io);

        if(link->real && std::find(present.begin(), present.end(), link->real.load()) == present.end())
        {
            link->real.load()->UnregisterUpdateCallback(link.get());
            link->real = nullptr;
        }
    }
}

void CalibrationEngine::AdoptMovedDevices(const std::vector<DeviceInfo>& found)
{
    /*-----------------------------------------------------*\
    | A device seen for the first time, at a new location,  |
    | while the only calibrated one of the same model and   |
    | serial is gone: it was moved to another slot or port. |
    \*-----------------------------------------------------*/
    if(api->GetDetectionPercent() < 100)
    {
        return;
    }

    auto base = [](const std::string& key){ return key.substr(0, key.rfind('|')); };

    for(const DeviceInfo& device : found)
    {
        if(known.count(device.key))
        {
            continue;
        }

        std::vector<std::string> candidates;

        for(const auto& entry : calibrations)
        {
            const bool here = std::any_of(found.begin(), found.end(), [&](const DeviceInfo& d){ return d.key == entry.first; });

            if(!here && base(entry.first) == base(device.key))
            {
                candidates.push_back(entry.first);
            }
        }

        if(candidates.size() == 1)
        {
            calibrations[device.key] = calibrations[candidates[0]];
            calibrations.erase(candidates[0]);
            known.erase(candidates[0]);
        }

        known.insert(device.key);
        save_timer.start();
    }
}

void CalibrationEngine::Sync()
{
    if(!running || syncing)
    {
        return;
    }
    syncing = true;

    /*-----------------------------------------------------*\
    | Collect the real devices on this computer             |
    \*-----------------------------------------------------*/
    std::vector<DeviceInfo>                 found;
    std::vector<RGBControllerInterface*>    found_real;
    std::map<std::string, int>              seen;
    std::vector<LinkPtr>                    current = CopyLinks();

    has_remote = false;

    const std::vector<RGBControllerInterface*> controllers = ReadControllers();

    for(std::set<RGBControllerInterface*>::iterator it = hidden.begin(); it != hidden.end(); )
    {
        it = (std::find(controllers.begin(), controllers.end(), *it) == controllers.end()) ? hidden.erase(it) : std::next(it);
    }

    for(RGBControllerInterface* controller : controllers)
    {
        const controller_flags flags = controller->GetFlags();

        if(flags & CONTROLLER_FLAG_VIRTUAL)
        {
            continue;
        }

        if(flags & CONTROLLER_FLAG_REMOTE)
        {
            has_remote = true;
            continue;
        }

        /*-------------------------------------------------*\
        | Hidden by the user's choice or by another plugin  |
        \*-------------------------------------------------*/
        if((flags & CONTROLLER_FLAG_HIDDEN) && !hidden.count(controller))
        {
            continue;
        }

        DeviceInfo info;
        info.name       = controller->GetDisplayName();
        info.location   = controller->GetLocation();
        info.type       = controller->GetDeviceType();
        info.key        = controller->GetName() + "|" + controller->GetVendor() + "|" + controller->GetSerial() + "|" + StableLocation(info.location);

        const int duplicate = seen[info.key]++;
        if(duplicate > 0)
        {
            info.key += " #" + std::to_string(duplicate + 1);
        }

        for(unsigned int zone_idx = 0; zone_idx < controller->GetZoneCount(); zone_idx++)
        {
            info.zones.push_back(controller->GetZoneDisplayName(zone_idx));
        }

        found.push_back(info);
        found_real.push_back(controller);
    }

    AdoptMovedDevices(found);

    /*-----------------------------------------------------*\
    | Drop stand-ins that are no longer valid or needed     |
    \*-----------------------------------------------------*/
    for(const LinkPtr& link : current)
    {
        std::size_t idx = 0;
        while(idx < found.size() && !(found_real[idx] == link->real && found[idx].key == link->key))
        {
            idx++;
        }

        const bool present = idx < found.size();
        const bool wanted  = testing || IsCalibrated(link->key);

        if(!present || !wanted || link->rebuild)
        {
            RemoveLink(link, present && !wanted);
        }
    }

    /*-----------------------------------------------------*\
    | Create the missing ones                               |
    \*-----------------------------------------------------*/
    for(std::size_t idx = 0; idx < found.size(); idx++)
    {
        if((testing || IsCalibrated(found[idx].key)) && !FindLink(found[idx].key))
        {
            CreateLink(found_real[idx], found[idx]);
        }
    }

    devices = found;

    /*-----------------------------------------------------*\
    | A device may have been removed while this ran. Its    |
    | deletion waits for the UI thread, so checking before  |
    | returning closes the gap.                             |
    \*-----------------------------------------------------*/
    DetachMissing();

    syncing = false;

    emit DevicesChanged();
}

RGBController_Setup CalibrationEngine::BuildSetup(RGBControllerInterface* source)
{
    RGBController_Setup setup = {};

    setup.name          = source->GetDisplayName();
    setup.vendor        = source->GetVendor();
    setup.description   = source->GetDescription();
    setup.version       = source->GetVersion();
    setup.serial        = source->GetSerial();
    setup.location      = source->GetLocation();
    setup.type          = source->GetDeviceType();
    setup.flags         = CONTROLLER_FLAG_VIRTUAL;
    setup.active_mode   = source->GetActiveMode();

    const json description = api->GetDeviceDescriptionJSON(source);

    if(description.contains("modes"))
    {
        for(const json& mode_json : description["modes"])
        {
            setup.modes.push_back(api->SetModeDescriptionJSON(mode_json));
        }
    }

    for(unsigned int zone_idx = 0; zone_idx < source->GetZoneCount(); zone_idx++)
    {
        setup.zones.push_back(source->GetZone(zone_idx));
    }

    for(unsigned int led_idx = 0; led_idx < source->GetLEDCount(); led_idx++)
    {
        led new_led;
        new_led.name = source->GetLEDDisplayName(led_idx);
        setup.leds.push_back(new_led);
    }

    return setup;
}

CalibrationEngine::LinkPtr CalibrationEngine::CreateLink(RGBControllerInterface* real, const DeviceInfo& info)
{
    LinkPtr link    = std::make_shared<Link>();
    link->engine    = this;
    link->key       = info.key;
    link->info      = info;
    link->led_count = CountLEDs(real);
    link->test_enter = testing.load();

    for(unsigned int zone_idx = 0; zone_idx < real->GetZoneCount(); zone_idx++)
    {
        link->led_table.insert(link->led_table.end(), real->GetLEDsInZone(zone_idx), zone_idx + 1);
    }

    UpdateTables(link);

    /*-----------------------------------------------------*\
    | Work out what the device is meant to be showing. If   |
    | it holds exactly what we sent it earlier, the colors  |
    | are already corrected, so go back to the originals.   |
    \*-----------------------------------------------------*/
    std::vector<RGBColor>   current(link->led_count);
    std::vector<RGBColor>   raw;
    RGBController_Setup     setup = BuildSetup(real);

    for(unsigned int i = 0; i < link->led_count; i++)
    {
        current[i] = real->GetColor(i);
    }
    raw = current;

    {
        std::lock_guard<std::mutex> lock(snapshots_mutex);

        std::vector<const Snapshot*> snapshots;
        for(const auto* source : {&snapshots_session, &snapshots_profile, &snapshots_saved})
        {
            auto it = source->find(link->key);
            if(it != source->end())
            {
                snapshots.push_back(&it->second);
            }
        }

        for(const Snapshot* snapshot : snapshots)
        {
            /*---------------------------------------------*\
            | Sizes differ after a zone was resized. The    |
            | LEDs that were there before are still ours.   |
            \*---------------------------------------------*/
            const std::size_t count = std::min(current.size(), snapshot->sent.size());

            if(count > 0 && snapshot->raw.size() == snapshot->sent.size()
            && std::equal(current.begin(), current.begin() + count, snapshot->sent.begin()))
            {
                std::copy(snapshot->raw.begin(), snapshot->raw.begin() + count, raw.begin());
                break;
            }
        }

        for(std::size_t m = 0; m < setup.modes.size(); m++)
        {
            for(const Snapshot* snapshot : snapshots)
            {
                auto mode_sent = snapshot->mode_sent.find((int)m);
                auto mode_raw  = snapshot->mode_raw.find((int)m);

                if(mode_sent != snapshot->mode_sent.end() && mode_raw != snapshot->mode_raw.end()
                && !mode_sent->second.empty() && mode_sent->second == setup.modes[m].colors
                && mode_raw->second.size() == mode_sent->second.size())
                {
                    link->mode_sent[(int)m] = mode_sent->second;
                    setup.modes[m].colors   = mode_raw->second;
                    break;
                }
            }
        }
    }

    setup.location                  = "Calibrated: " + StableLocation(info.location);
    setup.object_ptr                = link.get();
    setup.DeviceConfigureZone       = VirtConfigureZone;
    setup.DeviceUpdateZoneMode      = VirtUpdateZoneMode;
    setup.DeviceSaveMode            = VirtSaveMode;

    RGBControllerInterface* virt    = api->CreateVirtualRGBController(&setup);

    bool needs_push = testing;

    link->sent_before = current;
    link->sent.resize(link->led_count);

    for(unsigned int i = 0; i < link->led_count; i++)
    {
        virt->SetColor(i, raw[i]);
        link->sent[i]   = CorrectLED(link.get(), i, raw[i]);
        needs_push      = needs_push || (link->sent[i] != current[i]);
    }

    {
        std::lock_guard<std::mutex> io(link->io);
        link->real   = real;
        link->source = real;
        link->virt   = virt;
    }

    StartWorker(link.get());
    virt->RegisterUpdateCallback(VirtCallback, link.get());
    real->RegisterUpdateCallback(RealCallback, link.get());
    hidden.insert(real);
    real->SetHidden(true);

    {
        std::lock_guard<std::mutex> lock(links_mutex);
        links.push_back(link);
    }

    api->RegisterVirtualRGBController(virt);

    if(needs_push || virt->GetModeColorMode(virt->GetActiveMode()) == MODE_COLORS_MODE_SPECIFIC)
    {
        Refresh(link);
    }

    return link;
}

void CalibrationEngine::RemoveLink(const LinkPtr& link, bool restore)
{
    const Snapshot snapshot = TakeSnapshot(link);

    RGBControllerInterface* real;
    RGBControllerInterface* virt;
    {
        std::lock_guard<std::mutex> io(link->io);
        real       = link->real;
        virt       = link->virt;
        link->real = nullptr;
    }

    if(real)
    {
        real->UnregisterUpdateCallback(link.get());
    }

    virt->UnregisterUpdateCallback(link.get());
    StopWorker(link.get());

    if(real && restore)
    {
        /*-------------------------------------------------*\
        | Hand the original colors back to the real device  |
        \*-------------------------------------------------*/
        for(unsigned int m = 0; m < virt->GetModeCount(); m++)
        {
            real->SetModeColorsCount(m, virt->GetModeColorsCount(m));
            for(unsigned int c = 0; c < virt->GetModeColorsCount(m); c++)
            {
                real->SetModeColor(m, c, virt->GetModeColor(m, c));
            }
            real->SetModeSpeed(m, virt->GetModeSpeed(m));
            real->SetModeBrightness(m, virt->GetModeBrightness(m));
            real->SetModeDirection(m, virt->GetModeDirection(m));
            real->SetModeColorMode(m, virt->GetModeColorMode(m));
        }
        for(unsigned int i = 0; i < link->led_count; i++)
        {
            real->SetColor(i, virt->GetColor(i));
        }

        const int active = virt->GetActiveMode();
        real->SetActiveMode(active);

        if(real->GetModeColorMode(active) == MODE_COLORS_PER_LED)
        {
            real->UpdateLEDs();
        }

        real->SetHidden(false);
        hidden.erase(real);
    }

    {
        std::lock_guard<std::mutex> lock(snapshots_mutex);
        if(restore)
        {
            snapshots_session.erase(link->key);
            snapshots_saved.erase(link->key);
        }
        else
        {
            snapshots_session[link->key] = snapshot;
        }
    }

    {
        std::lock_guard<std::mutex> lock(links_mutex);
        links.erase(std::remove(links.begin(), links.end(), link), links.end());
    }

    /*-----------------------------------------------------*\
    | Unregistering from the UI thread also removes the     |
    | device's tab before returning, so deleting is safe.   |
    | Deleting waits for the stand-in's thread to finish.   |
    \*-----------------------------------------------------*/
    api->UnregisterVirtualRGBController(virt);
    api->DeleteVirtualRGBController(virt);

    std::lock_guard<std::mutex> io(link->io);
    link->virt = nullptr;
}

void CalibrationEngine::UpdateTables(const LinkPtr& link)
{
    std::vector<CalibrationTable> tables;

    for(int zone = WHOLE_DEVICE; zone < (int)link->info.zones.size(); zone++)
    {
        tables.push_back(CalibrationTable(bypass ? Calibration() : GetCalibration(link->key, zone)));
    }

    std::lock_guard<std::mutex> data(link->data);
    link->tables = tables;
}

void CalibrationEngine::Refresh(const LinkPtr& link)
{
    RGBControllerInterface* virt = link->virt;

    if(!virt)
    {
        return;
    }

    if(testing)
    {
        virt->UpdateLEDs();
        return;
    }

    switch(virt->GetModeColorMode(virt->GetActiveMode()))
    {
        case MODE_COLORS_PER_LED:
            virt->UpdateLEDs();
            break;

        case MODE_COLORS_MODE_SPECIFIC:
            virt->UpdateMode();
            break;
    }

    if(virt->SupportsPerZoneModes())
    {
        for(unsigned int zone_idx = 0; zone_idx < virt->GetZoneCount(); zone_idx++)
        {
            if(virt->GetZoneActiveMode(zone_idx) >= 0)
            {
                virt->UpdateZoneMode(zone_idx);
            }
        }
    }
}

CalibrationEngine::Snapshot CalibrationEngine::TakeSnapshot(const LinkPtr& link)
{
    Snapshot                    snapshot;
    std::lock_guard<std::mutex> io(link->io);

    if(!link->virt)
    {
        return snapshot;
    }

    snapshot.active_mode = link->virt->GetActiveMode();

    for(unsigned int i = 0; i < link->led_count; i++)
    {
        snapshot.raw.push_back(link->virt->GetColor(i));
        snapshot.sent.push_back(CorrectLED(link.get(), i, snapshot.raw.back()));
    }

    {
        std::lock_guard<std::mutex> data(link->data);
        snapshot.mode_sent = link->mode_sent;
        if(!testing)
        {
            snapshot.sent = link->sent;
        }
    }

    for(const auto& entry : snapshot.mode_sent)
    {
        std::vector<RGBColor>& colors = snapshot.mode_raw[entry.first];
        for(unsigned int c = 0; c < link->virt->GetModeColorsCount(entry.first); c++)
        {
            colors.push_back(link->virt->GetModeColor(entry.first, c));
        }
    }

    return snapshot;
}

/*---------------------------------------------------------*\
| Stand-in to real device                                   |
\*---------------------------------------------------------*/
RGBColor CalibrationEngine::CorrectLED(Link* link, unsigned int led, RGBColor color)
{
    std::lock_guard<std::mutex> data(link->data);
    const unsigned int table = (led < link->led_table.size()) ? link->led_table[led] : 0;
    return (table < link->tables.size()) ? link->tables[table].Correct(color) : color;
}

void CalibrationEngine::WriteTest(Link* link)
{
    RGBControllerInterface* real  = link->real;
    const RGBColor          color = test_color;

    if(link->test_enter.exchange(false))
    {
        real->SetCustomMode();
    }

    const int active = real->GetActiveMode();

    if(real->GetModeColorMode(active) == MODE_COLORS_MODE_SPECIFIC)
    {
        RGBColor corrected;
        {
            std::lock_guard<std::mutex> data(link->data);
            corrected = link->tables[0].Correct(color);
        }
        for(unsigned int c = 0; c < real->GetModeColorsCount(active); c++)
        {
            real->SetModeColor(active, c, corrected);
        }
        real->UpdateMode();
        return;
    }

    for(unsigned int i = 0; i < link->led_count; i++)
    {
        const RGBColor corrected = CorrectLED(link, i, color);
        {
            std::lock_guard<std::mutex> data(link->data);
            link->sent_before[i] = link->sent[i];
            link->sent[i]        = corrected;
        }
        real->SetColor(i, corrected);
    }
    real->UpdateLEDs();
}

void CalibrationEngine::StartWorker(Link* link)
{
    link->worker = std::thread([this, link]
    {
        std::unique_lock<std::mutex> lock(link->work_mutex);

        while(true)
        {
            link->work_ready.wait(lock, [link]{ return link->work_stop || link->work_leds || link->work_mode; });

            if(link->work_stop)
            {
                return;
            }

            const bool mode = link->work_mode;
            const bool leds = link->work_leds;
            link->work_mode = false;
            link->work_leds = false;
            lock.unlock();

            /*---------------------------------------------*\
            | Mode first, as OpenRGB does, since some       |
            | devices ignore colors sent in another mode    |
            \*---------------------------------------------*/
            if(mode)
            {
                PushMode(link, false);
            }
            if(leds)
            {
                PushLEDs(link);
            }

            lock.lock();
        }
    });
}

void CalibrationEngine::StopWorker(Link* link)
{
    {
        std::lock_guard<std::mutex> lock(link->work_mutex);
        link->work_stop = true;
    }
    link->work_ready.notify_one();

    if(link->worker.joinable())
    {
        link->worker.join();
    }
}

void CalibrationEngine::VirtCallback(void* arg, unsigned int reason, void* /*controller*/)
{
    Link* link = (Link*)arg;

    const bool from_zone_mode = (zone_mode_link == link);
    zone_mode_link = nullptr;

    {
        std::lock_guard<std::mutex> lock(link->work_mutex);

        if(reason == RGBCONTROLLER_UPDATE_REASON_UPDATELEDS)
        {
            link->work_leds = true;
        }
        else if(reason == RGBCONTROLLER_UPDATE_REASON_UPDATEMODE && !from_zone_mode)
        {
            link->work_mode = true;
        }
        else
        {
            return;
        }
    }
    link->work_ready.notify_one();
}

void CalibrationEngine::PushLEDs(Link* link)
{
    std::lock_guard<std::mutex> io(link->io);

    if(!link->real || !link->virt)
    {
        return;
    }

    WritingScope writing(link);

    if(testing)
    {
        WriteTest(link);
        return;
    }

    for(unsigned int i = 0; i < link->led_count; i++)
    {
        const RGBColor corrected = CorrectLED(link, i, link->virt->GetColor(i));
        {
            std::lock_guard<std::mutex> data(link->data);
            link->sent_before[i] = link->sent[i];
            link->sent[i]        = corrected;
        }
        link->real.load()->SetColor(i, corrected);
    }

    link->real.load()->UpdateLEDs();
}

void CalibrationEngine::PushMode(Link* link, bool save)
{
    std::lock_guard<std::mutex> io(link->io);

    if(!link->real || !link->virt || testing)
    {
        return;
    }

    RGBControllerInterface* real   = link->real;
    RGBControllerInterface* virt   = link->virt;
    const int               active = virt->GetActiveMode();

    if(active < 0)
    {
        return;
    }

    WritingScope          writing(link);
    std::vector<RGBColor> corrected;

    for(unsigned int c = 0; c < virt->GetModeColorsCount(active); c++)
    {
        corrected.push_back(virt->GetModeColor(active, c));
    }
    {
        std::lock_guard<std::mutex> data(link->data);
        for(RGBColor& color : corrected)
        {
            color = link->tables[0].Correct(color);
        }
        if(!corrected.empty())
        {
            link->mode_sent[active] = corrected;
        }
    }

    real->SetModeColorsCount(active, (unsigned int)corrected.size());
    for(unsigned int c = 0; c < corrected.size(); c++)
    {
        real->SetModeColor(active, c, corrected[c]);
    }
    real->SetModeSpeed(active, virt->GetModeSpeed(active));
    real->SetModeBrightness(active, virt->GetModeBrightness(active));
    real->SetModeDirection(active, virt->GetModeDirection(active));
    real->SetModeColorMode(active, virt->GetModeColorMode(active));

    /*-----------------------------------------------------*\
    | This also queues the mode update                      |
    \*-----------------------------------------------------*/
    real->SetActiveMode(active);

    if(save)
    {
        real->SaveMode();
    }
}

void CalibrationEngine::PushZoneMode(Link* link, int zone)
{
    std::lock_guard<std::mutex> io(link->io);

    if(!link->real || !link->virt || testing)
    {
        return;
    }

    RGBControllerInterface* real   = link->real;
    RGBControllerInterface* virt   = link->virt;
    const int               active = virt->GetZoneActiveMode(zone);
    WritingScope            writing(link);

    if(active >= 0)
    {
        const unsigned int count = virt->GetZoneModeColorsCount(zone, active);
        real->SetZoneModeColorsCount(zone, active, count);

        for(unsigned int c = 0; c < count; c++)
        {
            RGBColor color = virt->GetZoneModeColor(zone, active, c);
            {
                std::lock_guard<std::mutex> data(link->data);
                color = link->tables[zone + 1].Correct(color);
            }
            real->SetZoneModeColor(zone, active, c, color);
        }
        real->SetZoneModeSpeed(zone, active, virt->GetZoneModeSpeed(zone, active));
        real->SetZoneModeBrightness(zone, active, virt->GetZoneModeBrightness(zone, active));
        real->SetZoneModeDirection(zone, active, virt->GetZoneModeDirection(zone, active));
        real->SetZoneModeColorMode(zone, active, virt->GetZoneModeColorMode(zone, active));
    }

    real->SetZoneActiveMode(zone, active);
    real->UpdateZoneMode(zone);
}

void CalibrationEngine::VirtUpdateZoneMode(void* arg, int zone)
{
    Link* link = (Link*)arg;
    link->engine->PushZoneMode(link, zone);
    zone_mode_link = link;
}

void CalibrationEngine::VirtSaveMode(void* arg)
{
    Link* link = (Link*)arg;
    link->engine->PushMode(link, true);
}

void CalibrationEngine::VirtConfigureZone(void* arg, int zone)
{
    /*-----------------------------------------------------*\
    | Apply to the real device right away, because OpenRGB  |
    | saves its configuration next and skips stand-ins      |
    \*-----------------------------------------------------*/
    Link* link = (Link*)arg;
    {
        std::lock_guard<std::mutex> io(link->io);

        if(!link->real || !link->virt)
        {
            return;
        }

        WritingScope writing(link);
        link->real.load()->ConfigureZone(zone, link->virt->GetZone(zone));
    }
    link->rebuild = true;
    link->engine->QueueSync();
}

/*---------------------------------------------------------*\
| Real device to stand-in                                   |
|   Something other than this plugin wrote to the hidden    |
|   device, for example a profile saved before the plugin   |
|   was installed, or an SDK client. Take the colors over   |
|   so they get corrected as well.                          |
|                                                           |
|   OpenRGB holds the device's callback lock here, so this  |
|   must not take link->io or call Update on the device.    |
\*---------------------------------------------------------*/
void CalibrationEngine::RealCallback(void* arg, unsigned int reason, void* /*controller*/)
{
    Link* link = (Link*)arg;

    if(writing_link == link)
    {
        return;
    }

    switch(reason)
    {
        case RGBCONTROLLER_UPDATE_REASON_UPDATELEDS:
            link->engine->AdoptLEDs(link, link->source);
            break;

        case RGBCONTROLLER_UPDATE_REASON_UPDATEMODE:
        case RGBCONTROLLER_UPDATE_REASON_SAVEMODE:
            link->engine->AdoptMode(link, link->source);
            break;

        case RGBCONTROLLER_UPDATE_REASON_CONFIGUREZONE:
        case RGBCONTROLLER_UPDATE_REASON_CLEARSEGMENTS:
        case RGBCONTROLLER_UPDATE_REASON_ADDSEGMENT:
        case RGBCONTROLLER_UPDATE_REASON_CONFIGUREDEVICE:
        case RGBCONTROLLER_UPDATE_REASON_DEVICE_CHANGED:
            link->rebuild = true;
            link->engine->QueueSync();
            break;
    }
}

void CalibrationEngine::AdoptLEDs(Link* link, RGBControllerInterface* real)
{
    bool adopted = false;

    for(unsigned int i = 0; i < link->led_count; i++)
    {
        const RGBColor  color       = real->GetColor(i);
        const RGBColor  corrected   = CorrectLED(link, i, color);
        {
            /*---------------------------------------------*\
            | Still holds what we wrote: not a new color    |
            \*---------------------------------------------*/
            std::lock_guard<std::mutex> data(link->data);
            if(color == link->sent[i] || color == link->sent_before[i])
            {
                continue;
            }
            link->sent_before[i] = link->sent[i];
            link->sent[i]        = corrected;
        }
        link->virt->SetColor(i, color);
        real->SetColor(i, corrected);
        adopted = true;
    }

    if(adopted)
    {
        link->virt->UpdateLEDs();
    }
}

void CalibrationEngine::AdoptMode(Link* link, RGBControllerInterface* real)
{
    RGBControllerInterface* virt   = link->virt;
    const int               active = real->GetActiveMode();

    if(active < 0)
    {
        return;
    }

    std::vector<RGBColor> sent;
    {
        std::lock_guard<std::mutex> data(link->data);
        auto it = link->mode_sent.find(active);
        if(it != link->mode_sent.end())
        {
            sent = it->second;
        }
    }

    bool changed = virt->GetActiveMode()             != active
                || virt->GetModeSpeed(active)        != real->GetModeSpeed(active)
                || virt->GetModeBrightness(active)   != real->GetModeBrightness(active)
                || virt->GetModeDirection(active)    != real->GetModeDirection(active)
                || virt->GetModeColorMode(active)    != real->GetModeColorMode(active)
                || virt->GetModeColorsCount(active)  != real->GetModeColorsCount(active);

    virt->SetModeColorsCount(active, real->GetModeColorsCount(active));

    for(unsigned int c = 0; c < real->GetModeColorsCount(active); c++)
    {
        const RGBColor color = real->GetModeColor(active, c);

        if((c >= sent.size() || sent[c] != color) && virt->GetModeColor(active, c) != color)
        {
            virt->SetModeColor(active, c, color);
            changed = true;
        }
    }

    const bool needs_correction = real->GetModeColorMode(active) == MODE_COLORS_MODE_SPECIFIC && sent.empty();

    if(changed || needs_correction)
    {
        virt->SetModeSpeed(active, real->GetModeSpeed(active));
        virt->SetModeBrightness(active, real->GetModeBrightness(active));
        virt->SetModeDirection(active, real->GetModeDirection(active));
        virt->SetModeColorMode(active, real->GetModeColorMode(active));
        virt->SetActiveMode(active);
    }
}

/*---------------------------------------------------------*\
| Profiles                                                  |
|   OpenRGB saves the stand-in and the hidden device. Next  |
|   to that, keep which corrected color came from which     |
|   original, so no load order can correct a color twice.   |
\*---------------------------------------------------------*/
json CalibrationEngine::OnProfileSave()
{
    json data = json::object();

    for(const LinkPtr& link : CopyLinks())
    {
        data["devices"][link->key] = TakeSnapshot(link).ToJson();
    }

    return data;
}

void CalibrationEngine::OnProfileLoad(const json& data)
{
    if(QThread::currentThread() != thread())
    {
        QMetaObject::invokeMethod(this, [this, data]{ OnProfileLoad(data); }, Qt::QueuedConnection);
        return;
    }

    std::map<std::string, Snapshot> loaded;

    if(data.is_object() && data.contains("devices") && data["devices"].is_object())
    {
        for(json::const_iterator it = data["devices"].begin(); it != data["devices"].end(); ++it)
        {
            loaded[it.key()] = Snapshot::FromJson(it.value());
        }
    }

    for(const LinkPtr& link : CopyLinks())
    {
        auto it = loaded.find(link->key);

        if(it == loaded.end() || !link->virt || it->second.raw.size() != link->led_count || it->second.sent.size() != link->led_count)
        {
            continue;
        }

        bool corrected_twice = it->second.raw != it->second.sent;

        for(unsigned int i = 0; i < link->led_count && corrected_twice; i++)
        {
            corrected_twice = link->virt->GetColor(i) == it->second.sent[i];
        }

        if(corrected_twice)
        {
            for(unsigned int i = 0; i < link->led_count; i++)
            {
                link->virt->SetColor(i, it->second.raw[i]);
            }
            Refresh(link);
        }
    }

    std::lock_guard<std::mutex> lock(snapshots_mutex);
    snapshots_profile = loaded;
}

/*---------------------------------------------------------*\
| Saved calibration                                         |
\*---------------------------------------------------------*/
QString CalibrationEngine::FilePath() const
{
    return QString::fromStdString((api->GetConfigurationDirectory() / "ColorCalibration.json").generic_u8string());
}

void CalibrationEngine::LoadFile()
{
    QFile file(FilePath());

    if(!file.open(QIODevice::ReadOnly))
    {
        return;
    }

    const json data = json::parse(file.readAll().toStdString(), nullptr, false);
    file.close();

    if(!data.is_object())
    {
        /*-------------------------------------------------*\
        | Keep the damaged file instead of overwriting it   |
        \*-------------------------------------------------*/
        QFile::remove(FilePath() + ".broken");
        QFile::rename(FilePath(), FilePath() + ".broken");
        return;
    }

    const json stored = data.value("devices", json::object());

    for(json::const_iterator it = stored.begin(); stored.is_object() && it != stored.end(); ++it)
    {
        if(!it.value().is_object())
        {
            continue;
        }

        DeviceCalibration   entry;
        const json&         value = it.value();

        if(value.contains("name") && value["name"].is_string())
        {
            entry.name = value["name"].get<std::string>();
        }
        if(value.contains("whole"))
        {
            entry.whole = Calibration::FromJson(value["whole"]);
        }
        if(value.contains("zones") && value["zones"].is_object())
        {
            for(json::const_iterator z = value["zones"].begin(); z != value["zones"].end(); ++z)
            {
                entry.zones[std::atoi(z.key().c_str())] = Calibration::FromJson(z.value());
            }
        }
        calibrations[it.key()] = entry;
    }

    if(data.contains("known") && data["known"].is_array())
    {
        for(const json& key : data["known"])
        {
            if(key.is_string())
            {
                known.insert(key.get<std::string>());
            }
        }
    }

    if(data.contains("last_state") && data["last_state"].is_object())
    {
        std::lock_guard<std::mutex> lock(snapshots_mutex);
        for(json::const_iterator it = data["last_state"].begin(); it != data["last_state"].end(); ++it)
        {
            snapshots_saved[it.key()] = Snapshot::FromJson(it.value());
        }
    }
}

void CalibrationEngine::SaveFile()
{
    json data;
    data["version"] = 1;
    data["known"]   = known;
    data["devices"] = json::object();

    for(const auto& entry : calibrations)
    {
        json device;
        device["name"]  = entry.second.name;
        device["whole"] = entry.second.whole.ToJson();

        for(const auto& zone : entry.second.zones)
        {
            device["zones"][std::to_string(zone.first)] = zone.second.ToJson();
        }
        data["devices"][entry.first] = device;
    }

    {
        std::lock_guard<std::mutex> lock(snapshots_mutex);
        for(const auto& entry : snapshots_saved)
        {
            data["last_state"][entry.first] = entry.second.ToJson();
        }
    }

    /*-----------------------------------------------------*\
    | QSaveFile replaces the old file only once the new one |
    | is complete. Device strings may hold invalid UTF-8.   |
    \*-----------------------------------------------------*/
    QSaveFile file(FilePath());

    if(file.open(QIODevice::WriteOnly))
    {
        const std::string text = data.dump(4, ' ', false, json::error_handler_t::replace);
        file.write(text.data(), (qint64)text.size());
        file.commit();
    }
}

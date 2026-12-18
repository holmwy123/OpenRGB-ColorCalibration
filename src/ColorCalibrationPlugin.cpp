/*---------------------------------------------------------*\
| ColorCalibrationPlugin.cpp                                |
|                                                           |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "ColorCalibrationPlugin.h"
#include "CalibrationEngine.h"
#include "CalibrationPage.h"
#include "ResourceManagerCallback.h"
#include <QVBoxLayout>

ColorCalibrationPlugin::~ColorCalibrationPlugin()
{
    Unload();
}

OpenRGBPluginInfo ColorCalibrationPlugin::GetPluginInfo()
{
    OpenRGBPluginInfo info;

    info.Name               = "Color Calibration";
    info.Description        = "Corrects each device's color cast so the same color looks the same everywhere";
    info.Version            = "1.0.0";
    info.Commit             = "";
    info.URL                = "https://github.com/holmwy123/OpenRGB-ColorCalibration";
    info.Location           = OPENRGB_PLUGIN_LOCATION_TOP;
    info.Label              = "Color Calibration";
    info.TabIconString      = "";
    info.ProtocolVersion    = 0;

    return info;
}

unsigned int ColorCalibrationPlugin::GetPluginAPIVersion()
{
    return OPENRGB_PLUGIN_API_VERSION;
}

void ColorCalibrationPlugin::Load(OpenRGBPluginAPIInterface* plugin_api_ptr)
{
    if(!engine)
    {
        engine = new CalibrationEngine(plugin_api_ptr);
        engine->Start();
    }
}

QWidget* ColorCalibrationPlugin::GetWidget()
{
    /*-----------------------------------------------------*\
    | OpenRGB keeps the widget it is given after the plugin |
    | is unloaded. Give it a plain Qt widget and keep our   |
    | own class inside, where Unload() can delete it.       |
    \*-----------------------------------------------------*/
    QWidget*     shell  = new QWidget();
    QVBoxLayout* layout = new QVBoxLayout(shell);

    layout->setContentsMargins(0, 0, 0, 0);
    page = new CalibrationPage(engine, shell);
    layout->addWidget(page);

    return shell;
}

QMenu* ColorCalibrationPlugin::GetTrayMenu()
{
    return nullptr;
}

void ColorCalibrationPlugin::Unload()
{
    delete page.data();

    if(engine)
    {
        engine->Stop();
        delete engine;
        engine = nullptr;
    }
}

void ColorCalibrationPlugin::OnProfileAboutToLoad()
{
}

void ColorCalibrationPlugin::OnProfileLoad(nlohmann::json profile_data)
{
    if(engine)
    {
        engine->OnProfileLoad(profile_data);
    }
}

nlohmann::json ColorCalibrationPlugin::OnProfileSave()
{
    return engine ? engine->OnProfileSave() : nlohmann::json::object();
}

unsigned char* ColorCalibrationPlugin::OnSDKCommand(unsigned int /*pkt_id*/, unsigned char* /*pkt_data*/, unsigned int* pkt_size)
{
    if(pkt_size)
    {
        *pkt_size = 0;
    }
    return nullptr;
}

void ColorCalibrationPlugin::ProfileManagerUpdated(unsigned int /*update_reason*/)
{
}

void ColorCalibrationPlugin::ResourceManagerUpdated(unsigned int update_reason)
{
    if(engine && (update_reason == RESOURCEMANAGER_UPDATE_REASON_DEVICE_LIST_UPDATED
               || update_reason == RESOURCEMANAGER_UPDATE_REASON_DETECTION_COMPLETE))
    {
        engine->OnDeviceListUpdated();
    }
}

void ColorCalibrationPlugin::SettingsManagerUpdated(unsigned int /*update_reason*/)
{
}

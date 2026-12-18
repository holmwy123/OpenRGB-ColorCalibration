/*---------------------------------------------------------*\
| CalibrationPage.cpp                                       |
|                                                           |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#include "CalibrationPage.h"
#include "CalibrationEngine.h"
#include <QButtonGroup>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <map>

static const int KEY_ROLE  = Qt::UserRole;
static const int ZONE_ROLE = Qt::UserRole + 1;

CalibrationPage::CalibrationPage(CalibrationEngine* engine_ptr, QWidget* parent) : QWidget(parent), engine(engine_ptr)
{
    tree = new QTreeWidget();
    tree->setObjectName("CalibrationTree");
    tree->setHeaderLabels({tr("Device"), tr("Correction")});
    tree->header()->setStretchLastSection(false);
    tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree->setMinimumWidth(260);
    connect(tree, &QTreeWidget::currentItemChanged, this, [this]{ RefreshControls(); });

    QScrollArea* scroll = new QScrollArea();
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(BuildAdjust());

    QHBoxLayout* middle = new QHBoxLayout();
    middle->addWidget(tree, 2);
    middle->addWidget(scroll, 3);

    status = new QLabel();
    status->setObjectName("CalibrationStatus");
    status->setWordWrap(true);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addWidget(BuildTop());
    layout->addLayout(middle, 1);
    layout->addWidget(status);

    connect(engine, &CalibrationEngine::DevicesChanged, this, [this]{ RefreshDevices(); });
    RefreshDevices();
}

CalibrationPage::~CalibrationPage()
{
    updating = true;
}

QWidget* CalibrationPage::BuildTop()
{
    QWidget*     top    = new QWidget();
    QVBoxLayout* layout = new QVBoxLayout(top);
    layout->setContentsMargins(0, 0, 0, 0);

    QLabel* help = new QLabel(tr("Stop any running effects, then press Start matching. Leave the parts you already like alone, "
                                 "select the one that looks off, and adjust it until it matches. Changes save automatically."));
    help->setWordWrap(true);
    layout->addWidget(help);

    QHBoxLayout* row = new QHBoxLayout();
    layout->addLayout(row);

    match_button = new QPushButton(tr("Start matching"));
    match_button->setObjectName("MatchButton");
    match_button->setCheckable(true);
    row->addWidget(match_button);

    swatches = new QWidget();
    swatches->setEnabled(false);
    QHBoxLayout* swatch_row = new QHBoxLayout(swatches);
    swatch_row->setContentsMargins(0, 0, 0, 0);
    row->addWidget(swatches);

    struct Swatch { const char* name; int r, g, b; };
    static const Swatch colors[] =
    {
        { QT_TR_NOOP("White"),  255, 255, 255 }, { QT_TR_NOOP("Gray"),    110, 110, 110 },
        { QT_TR_NOOP("Red"),    255,   0,   0 }, { QT_TR_NOOP("Green"),     0, 255,   0 },
        { QT_TR_NOOP("Blue"),     0,   0, 255 }, { QT_TR_NOOP("Cyan"),      0, 255, 255 },
        { QT_TR_NOOP("Purple"), 160,   0, 255 }, { QT_TR_NOOP("Orange"),  255, 100,   0 },
    };

    QButtonGroup* group = new QButtonGroup(this);

    for(const Swatch& color : colors)
    {
        QPushButton* button = new QPushButton();
        const bool   light  = (color.r * 299 + color.g * 587 + color.b * 114) > 128000;

        button->setObjectName(QString("Swatch") + color.name);
        button->setCheckable(true);
        button->setFixedSize(34, 26);
        button->setToolTip(tr(color.name));
        button->setAccessibleName(tr(color.name));
        button->setStyleSheet(QString("QPushButton{background:rgb(%1,%2,%3);border:1px solid #777;border-radius:4px;}"
                                      "QPushButton:checked{border:3px solid %4;}"
                                      "QPushButton:disabled{background:#8888;}")
                              .arg(color.r).arg(color.g).arg(color.b).arg(light ? "#222" : "#fff"));
        group->addButton(button);
        swatch_row->addWidget(button);

        const unsigned int value = ToRGBColor((unsigned int)color.r, (unsigned int)color.g, (unsigned int)color.b);
        button->setChecked(value == test_color);

        connect(button, &QPushButton::clicked, this, [this, value]
        {
            test_color = value;
            engine->SetTest(true, test_color);
        });
    }

    row->addStretch(1);

    enabled_box = new QCheckBox(tr("Corrections on"));
    enabled_box->setObjectName("CorrectionsOn");
    enabled_box->setToolTip(tr("Switch off for a moment to compare before and after"));
    enabled_box->setChecked(true);
    row->addWidget(enabled_box);

    connect(match_button, &QPushButton::toggled, this, [this](bool on)
    {
        match_button->setText(on ? tr("Done matching") : tr("Start matching"));
        swatches->setEnabled(on);
        engine->SetTest(on, test_color);
        RefreshControls();
    });

    connect(enabled_box, &QCheckBox::toggled, this, [this](bool on)
    {
        engine->SetBypass(!on);
        RefreshControls();
    });

    return top;
}

QWidget* CalibrationPage::BuildAdjust()
{
    adjust = new QGroupBox();
    QVBoxLayout* layout = new QVBoxLayout(adjust);

    QLabel* nudge_label = new QLabel(tr("Compared to the others, it looks too..."));
    layout->addWidget(nudge_label);

    struct NudgeButton { const char* name; Nudge nudge; };
    static const NudgeButton nudges[] =
    {
        { QT_TR_NOOP("Yellow"), Nudge::TooYellow }, { QT_TR_NOOP("Blue"),  Nudge::TooBlue  },
        { QT_TR_NOOP("Red"),    Nudge::TooRed    }, { QT_TR_NOOP("Cyan"),  Nudge::TooCyan  },
        { QT_TR_NOOP("Green"),  Nudge::TooGreen  }, { QT_TR_NOOP("Pink"),  Nudge::TooPink  },
        { QT_TR_NOOP("Bright"), Nudge::TooBright }, { QT_TR_NOOP("Dim"),   Nudge::TooDim   },
    };

    QGridLayout* nudge_grid = new QGridLayout();
    layout->addLayout(nudge_grid);

    int index = 0;
    for(const NudgeButton& entry : nudges)
    {
        QPushButton* button = new QPushButton(tr(entry.name));
        button->setObjectName(QString("Too") + entry.name);
        button->setAutoRepeat(true);
        button->setAutoRepeatDelay(400);
        button->setAutoRepeatInterval(120);
        nudge_grid->addWidget(button, index / 4, index % 4);
        index++;

        const Nudge nudge = entry.nudge;
        connect(button, &QPushButton::clicked, this, [this, nudge]{ ApplyNudge(nudge); });
    }

    layout->addSpacing(8);
    layout->addWidget(new QLabel(tr("Fine tuning")));

    QGridLayout* grid = new QGridLayout();
    grid->setColumnStretch(1, 1);
    layout->addLayout(grid);

    AddControl(grid, tr("Red"),        tr("Red strength"),   Calibration::MIN_LEVEL, 1.0, &Calibration::red);
    AddControl(grid, tr("Green"),      tr("Green strength"), Calibration::MIN_LEVEL, 1.0, &Calibration::green);
    AddControl(grid, tr("Blue"),       tr("Blue strength"),  Calibration::MIN_LEVEL, 1.0, &Calibration::blue);
    AddControl(grid, tr("Brightness"), tr("Overall level"),  Calibration::MIN_LEVEL, 1.0, &Calibration::brightness);
    AddControl(grid, tr("Midtones"),   tr("Use with the Gray test color once White matches. Higher is darker."),
               Calibration::MIN_GAMMA, Calibration::MAX_GAMMA, &Calibration::gamma);

    QHBoxLayout* buttons = new QHBoxLayout();
    layout->addLayout(buttons);

    reset_button = new QPushButton(tr("Reset"));
    reset_button->setObjectName("ResetButton");
    copy_button  = new QPushButton(tr("Copy to identical devices"));
    copy_button->setObjectName("CopyButton");
    buttons->addWidget(reset_button);
    buttons->addWidget(copy_button);
    buttons->addStretch(1);
    layout->addStretch(1);

    connect(reset_button, &QPushButton::clicked, this, [this]
    {
        std::string key;
        int         zone;
        if(Selection(key, zone))
        {
            engine->ResetCalibration(key, zone);
            RefreshMarks();
            RefreshControls();
        }
    });

    connect(copy_button, &QPushButton::clicked, this, [this]
    {
        std::string key;
        int         zone;
        if(Selection(key, zone))
        {
            const int count = engine->CopyToIdentical(key);
            RefreshMarks();
            RefreshControls();
            status->setText(tr("Copied to %n other device(s).", "", count));
        }
    });

    return adjust;
}

void CalibrationPage::AddControl(QGridLayout* grid, const QString& name, const QString& tip, double lo, double hi, double Calibration::* value)
{
    const int       row     = grid->rowCount();
    QLabel*         label   = new QLabel(name);
    QSlider*        slider  = new QSlider(Qt::Horizontal);
    QDoubleSpinBox* box     = new QDoubleSpinBox();

    /*-----------------------------------------------------*\
    | Shown as percent, in steps of a tenth                 |
    \*-----------------------------------------------------*/
    slider->setRange((int)(lo * 1000), (int)(hi * 1000));
    slider->setPageStep(20);
    slider->setValue(1000);
    slider->setObjectName("Slider" + name);
    slider->setToolTip(tip);
    label->setToolTip(tip);
    label->setBuddy(box);
    box->setRange(lo * 100, hi * 100);
    box->setDecimals(1);
    box->setSingleStep(0.5);
    box->setSuffix(" %");
    box->setValue(100);
    box->setToolTip(tip);

    grid->addWidget(label,  row, 0);
    grid->addWidget(slider, row, 1);
    grid->addWidget(box,    row, 2);

    controls.push_back({slider, box, value});

    connect(slider, &QSlider::valueChanged, this, [this, box](int v)
    {
        if(!updating)
        {
            box->setValue(v / 10.0);
        }
    });

    connect(box, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this, slider](double v)
    {
        if(!updating)
        {
            updating = true;
            slider->setValue((int)(v * 10 + 0.5));
            updating = false;
            Store(FromControls());
        }
    });
}

bool CalibrationPage::Selection(std::string& key, int& zone) const
{
    const QTreeWidgetItem* item = tree->currentItem();

    if(!item)
    {
        return false;
    }

    key  = item->data(0, KEY_ROLE).toString().toStdString();
    zone = item->data(0, ZONE_ROLE).toInt();
    return true;
}

Calibration CalibrationPage::FromControls() const
{
    Calibration calibration;

    for(const Control& control : controls)
    {
        calibration.*(control.value) = control.box->value() / 100.0;
    }

    calibration.Clamp();
    return calibration;
}

void CalibrationPage::Store(const Calibration& calibration)
{
    std::string key;
    int         zone;

    if(Selection(key, zone))
    {
        engine->SetCalibration(key, zone, calibration);
        RefreshMarks();
    }
}

void CalibrationPage::ApplyNudge(Nudge nudge)
{
    std::string key;
    int         zone;

    if(!Selection(key, zone))
    {
        return;
    }

    Calibration calibration = engine->GetCalibration(key, zone);

    if(nudge == Nudge::TooDim && calibration.brightness >= 1.0)
    {
        status->setText(tr("This one is already at full brightness. Make the others dimmer to match it."));
        return;
    }

    calibration.Apply(nudge, 0.02);
    engine->SetCalibration(key, zone, calibration);
    RefreshMarks();
    RefreshControls();
}

void CalibrationPage::RefreshDevices()
{
    std::string selected_key;
    int         selected_zone   = CalibrationEngine::WHOLE_DEVICE;
    const bool  had_selection   = Selection(selected_key, selected_zone);

    QTreeWidgetItem* select = nullptr;

    tree->blockSignals(true);
    tree->clear();

    const std::vector<CalibrationEngine::DeviceInfo> devices = engine->GetDevices();
    std::map<std::string, int> total;
    std::map<std::string, int> number;

    for(const CalibrationEngine::DeviceInfo& device : devices)
    {
        total[device.name]++;
    }

    for(const CalibrationEngine::DeviceInfo& device : devices)
    {
        /*-------------------------------------------------*\
        | Number identical devices, such as sticks of RAM   |
        \*-------------------------------------------------*/
        QString label = QString::fromStdString(device.name);
        if(total[device.name] > 1)
        {
            label += QString(" (%1)").arg(++number[device.name]);
        }

        QTreeWidgetItem* item = new QTreeWidgetItem(tree, QStringList(label));
        item->setData(0, KEY_ROLE,  QString::fromStdString(device.key));
        item->setData(0, ZONE_ROLE, CalibrationEngine::WHOLE_DEVICE);
        item->setToolTip(0, QString::fromStdString(device.location));

        if(had_selection && device.key == selected_key)
        {
            select = item;
        }

        for(std::size_t zone = 0; device.zones.size() > 1 && zone < device.zones.size(); zone++)
        {
            QTreeWidgetItem* child = new QTreeWidgetItem(item, QStringList(QString::fromStdString(device.zones[zone])));
            child->setData(0, KEY_ROLE,  QString::fromStdString(device.key));
            child->setData(0, ZONE_ROLE, (int)zone);

            if(had_selection && device.key == selected_key && (int)zone == selected_zone)
            {
                select = child;
            }
        }
    }

    tree->expandAll();
    tree->setCurrentItem(select ? select : tree->topLevelItem(0));
    tree->blockSignals(false);

    RefreshMarks();
    RefreshControls();
}

void CalibrationPage::RefreshMarks()
{
    for(int i = 0; i < tree->topLevelItemCount(); i++)
    {
        QTreeWidgetItem*  item = tree->topLevelItem(i);
        const std::string key  = item->data(0, KEY_ROLE).toString().toStdString();

        item->setText(1, engine->IsCalibrated(key) ? tr("Adjusted") : QString());

        for(int c = 0; c < item->childCount(); c++)
        {
            const int zone = item->child(c)->data(0, ZONE_ROLE).toInt();
            item->child(c)->setText(1, engine->HasZoneOverride(key, zone) ? tr("Own setting") : QString());
        }
    }
}

void CalibrationPage::RefreshControls()
{
    std::string key;
    int         zone     = CalibrationEngine::WHOLE_DEVICE;
    const bool  selected = Selection(key, zone);

    adjust->setEnabled(selected);

    const Calibration calibration = selected ? engine->GetCalibration(key, zone) : Calibration();

    updating = true;
    for(const Control& control : controls)
    {
        control.box->setValue(calibration.*(control.value) * 100.0);
        control.slider->setValue((int)(calibration.*(control.value) * 1000 + 0.5));
    }
    updating = false;

    adjust->setTitle(selected ? tree->currentItem()->text(0) : tr("No device selected"));

    int identical = 0;
    if(selected)
    {
        const std::vector<CalibrationEngine::DeviceInfo> devices = engine->GetDevices();
        for(const CalibrationEngine::DeviceInfo& device : devices)
        {
            for(const CalibrationEngine::DeviceInfo& other : devices)
            {
                identical += device.key == key && other.key != key && other.name == device.name && other.zones == device.zones;
            }
        }
    }
    copy_button->setVisible(identical > 0 && zone == CalibrationEngine::WHOLE_DEVICE);
    copy_button->setEnabled(selected && engine->IsCalibrated(key));

    reset_button->setText(zone == CalibrationEngine::WHOLE_DEVICE ? tr("Reset") : tr("Use the device's setting"));

    if(tree->topLevelItemCount() == 0)
    {
        status->setText(engine->HasRemoteDevices()
            ? tr("Your devices are controlled by another copy of OpenRGB, such as the OpenRGB system service. "
                 "Corrections only work in the copy that controls the hardware directly.")
            : tr("No devices found yet."));
    }
    else if(!enabled_box->isChecked())
    {
        status->setText(tr("Corrections are off for comparison."));
    }
    else if(engine->IsTesting())
    {
        status->setText(tr("All devices show the test color. Start with White, then check the others. Press Done matching to go back to your lighting."));
    }
    else
    {
        status->setText(QString());
    }
}

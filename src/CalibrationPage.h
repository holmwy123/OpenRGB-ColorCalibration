/*---------------------------------------------------------*\
| CalibrationPage.h                                         |
|                                                           |
|   SPDX-License-Identifier: GPL-2.0-or-later               |
\*---------------------------------------------------------*/

#pragma once

#include <string>
#include <vector>
#include <QWidget>
#include "Calibration.h"

class CalibrationEngine;
class QCheckBox;
class QDoubleSpinBox;
class QGroupBox;
class QLabel;
class QPushButton;
class QSlider;
class QTreeWidget;
class QTreeWidgetItem;

class CalibrationPage : public QWidget
{
    Q_OBJECT

public:
    explicit CalibrationPage(CalibrationEngine* engine_ptr, QWidget* parent = nullptr);
    ~CalibrationPage() override;

private:
    struct Control
    {
        QSlider*        slider;
        QDoubleSpinBox* box;
        double Calibration::* value;
    };

    CalibrationEngine*      engine;
    QPushButton*            match_button;
    QWidget*                swatches;
    QCheckBox*              enabled_box;
    QTreeWidget*            tree;
    QGroupBox*              adjust;
    QLabel*                 status;
    QPushButton*            reset_button;
    QPushButton*            copy_button;
    std::vector<Control>    controls;
    unsigned int            test_color  = 0xFFFFFF;
    bool                    updating    = false;

    QWidget*        BuildTop();
    QWidget*        BuildAdjust();
    void            AddControl(class QGridLayout* grid, const QString& name, const QString& tip, double lo, double hi, double Calibration::* value);

    void            RefreshDevices();
    void            RefreshMarks();
    void            RefreshControls();
    bool            Selection(std::string& key, int& zone) const;
    Calibration     FromControls() const;
    void            Store(const Calibration& calibration);
    void            ApplyNudge(Nudge nudge);
};

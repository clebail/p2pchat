#pragma once
#include "dailydialog.h"

class HazeView;
class QPushButton;

// Le Haze du jour d'une conversation (cf. dailydialog.h pour le chrono, les résultats et la série)
class HazeDialog : public DailyDialog
{
    Q_OBJECT
public:
    explicit HazeDialog(Conversation &conversation, QWidget *parent = nullptr);

protected:
    void start() override;
    void showPlayed(const QString &payload) override;

private:
    HazeView *m_view;
    QPushButton *m_restart;
};

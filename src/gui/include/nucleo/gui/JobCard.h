#pragma once
#include <QFrame>
#include <QJsonObject>

class QLabel;
class QProgressBar;

namespace nucleo::gui {

// Compact card of one job (design §3): name, title, task, state chip, progress, last change.
class JobCard : public QFrame {
    Q_OBJECT
public:
    explicit JobCard(QWidget *parent = nullptr);
    void setJob(const QJsonObject &summary); // a job summary from GET .../jobs
    QString job() const { return m_job; }
    void setSelected(bool selected);
signals:
    void clicked(const QString &job);
protected:
    void mousePressEvent(QMouseEvent *e) override;
private:
    QString m_job;
    QLabel *m_name, *m_title, *m_state, *m_detail;
    QProgressBar *m_progress;
};

}

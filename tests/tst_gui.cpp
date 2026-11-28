// ParameterForm built from a task JSON (design §7.2).
#include "nucleo/gui/ParameterForm.h"

#include <QComboBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSpinBox>
#include <QTest>

using namespace nucleo::gui;

class TstGui : public QObject {
    Q_OBJECT
    QJsonObject task()
    {
        return QJsonDocument::fromJson(R"({"schema":1,"task":"t","execution":{"modes":["local"],"default":"local"},
          "groups":[{"id":"adv","title":"Advanced","collapsed":true}],
          "params":[
            {"id":"n","type":"integer","default":50000,"min":1,"max":100000},
            {"id":"r","type":"real","default":2.5,"decimals":2},
            {"id":"on","type":"checkbox","default":false},
            {"id":"mode","type":"combobox","options":[{"label":"Fast","value":"fast"},{"label":"Full","value":"full"}],"default":"full"},
            {"id":"eer","type":"integer","default":32,"visible_if":{"param":"mode","equals":"fast"},"group":"adv"},
            {"id":"src","type":"job_picker","job_types":["count"],"status_filter":["succeeded"]},
            {"id":"name","type":"text","default_from_prefs":"sample.name"},
            {"id":"list","type":"stringlist"},
            {"id":"f","type":"file"},
            {"id":"bad","type":"float"}
          ]})").object();
    }
    QJsonArray jobs()
    {
        return QJsonDocument::fromJson(R"([{"job":"J1","task":"count","title":"A","state":"succeeded"},
                                            {"job":"J2","task":"count","title":"B","state":"failed"},
                                            {"job":"J3","task":"other","title":"C","state":"succeeded"}])").array();
    }
private slots:
    void build()
    {
        ParameterForm form;
        form.setTask(task(), jobs(), {{"sample", QJsonObject{{"name", "apoferritin"}}}}, nullptr);
        // Unknown type reported, not skipped silently.
        QCOMPARE(form.problems().size(), 1);
        QVERIFY(form.problems().first().contains("float"));
        const QJsonObject v = form.values();
        QCOMPARE(v.value("n").toInt(), 50000);            // range set before the default: not clipped to 99
        QCOMPARE(v.value("r").toDouble(), 2.5);
        QCOMPARE(v.value("mode").toString(), QStringLiteral("full"));
        QVERIFY(!v.contains("eer"));                        // hidden: visible_if mode == fast
        QCOMPARE(v.value("name").toString(), QStringLiteral("apoferritin")); // default_from_prefs
        QVERIFY(!v.contains("src"));
    }

    void jobPickerAndRules()
    {
        ParameterForm form;
        form.setTask(task(), jobs(), {}, nullptr);
        // Only succeeded count jobs are offered: J1.
        QComboBox *src = nullptr;
        for (auto *c : form.findChildren<QComboBox *>())
            if (c->findData("J1") >= 0) src = c;
        QVERIFY(src);
        QCOMPARE(src->count(), 2); // "— none —" and J1
        QCOMPARE(src->findData("J2"), -1);
        QCOMPARE(src->findData("J3"), -1);
        form.setValues({{"src", "J1"}, {"mode", "fast"}, {"list", QJsonArray{"a", "b"}}});
        QJsonObject v = form.values();
        QCOMPARE(v.value("src").toString(), QStringLiteral("J1"));
        QCOMPARE(v.value("eer").toInt(), 32);               // now visible
        QCOMPARE(v.value("list").toArray().size(), 2);
        // A saved value that is no longer offered leaves the field empty: no substitute.
        form.setValues({{"src", "J9"}, {"mode", "gone"}});
        v = form.values();
        QVERIFY(!v.contains("src"));
        QVERIFY(!v.contains("mode"));
    }
};

QTEST_MAIN(TstGui)
#include "tst_gui.moc"

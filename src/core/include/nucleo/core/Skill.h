#pragma once
#include "nucleo/core/TaskSpec.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace nucleo {

// One input of a skill (docs/ai-link.md §3).
struct SkillInput {
    QString name;
    QString type;     // text, choice, int, number, bool, project, jobs, image, images
    QString label;
    bool required = false;
    QStringList choices;
    QJsonValue min, max, defaultValue;
    int maxChars = 4000; // text
    static const QStringList &types();
};

// An AI skill: a folder with SKILL.md (mff-ai's format: front matter name and description, a non-empty
// body) and skill.json (what Nucleo needs to run it), plus reference files (docs/ai-link.md §3).
struct Skill {
    static constexpr int kMaxAnswerTokens = 16384;   // mff-ai's limit
    static constexpr int kMaxGuardChars = 12000;     // mff-ai's guard checks at most this much text
    static constexpr int kMaxImagesPerCall = 10;     // mff-ai's limit

    QString name;
    QString description;
    QString body;          // SKILL.md after the front matter: the instructions (the system message)
    int version = 0;
    QString app;
    QString title;
    QList<SkillInput> inputs;
    QJsonArray context;    // the recipe (§4), checked by load()
    QString outputFormat;  // markdown, text, json
    QJsonObject outputSchema;
    int maxTokens = 1500;
    bool mustCite = false;
    bool checkNumbers = false;
    QString modelKind;     // text, vision
    QString modelPrefer;
    QJsonValue temperature;
    bool thinking = false;
    QStringList roles;     // user, admin
    bool ownDataOnly = true;
    int timeoutS = 600;
    int contextTokens = 60000;
    int maxImages = 10;
    QStringList files;     // reference files beside SKILL.md
    QString dir;
    QString skillMdSha256, skillJsonSha256;
    QJsonObject raw;       // skill.json

    // Loads and checks the folder. `name` (when not empty) is the name the front matter must give
    // (the folder's name for an installed skill; a job's snapshot folder is called "skill").
    static bool load(const QString &dir, const QString &name, Skill *out, QString *error);
    // The task JSON of the "ai" app's task for this skill (inputs become parameters).
    TaskSpec toTaskSpec() const;
    // The text inputs a person typed, one "name: value" block each, in the skill's order: what mff-ai's
    // question guard checks. Empty when the skill has no text input or none was given.
    QString guardText(const QJsonObject &params) const;
    const SkillInput *input(const QString &name) const;
    QJsonObject summary() const; // for GET /ai/skills
};

QString fileSha256(const QString &path);

}

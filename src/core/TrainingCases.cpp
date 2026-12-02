#include "nucleo/core/TrainingCases.h"

#include <QJsonDocument>

namespace nucleo {

namespace {
// docs/training-store.md §3.1.
constexpr char kCases[] = R"JSON([
 {"name": "crystal_drop", "title": "CrystalEye drop images", "score": [0, 9], "classes": [], "labels": ["crystal"],
  "subject_required": ["barcode", "drop"], "images_min": 1, "links": {}},
 {"name": "loop_centring", "title": "Optical loop centring", "score": null, "classes": [], "labels": ["click", "centre", "loop", "crystal"],
  "subject_required": [], "images_min": 1, "links": {"best_xray": ["xray_centring"]}},
 {"name": "xray_centring", "title": "X-ray centring", "score": [0, 9], "classes": [], "labels": [],
  "subject_required": [], "images_min": 1, "links": {"optical": ["loop_centring"]}},
 {"name": "diffraction_class", "title": "Screening diffraction images", "score": null, "classes": ["salt", "nothing", "protein"], "labels": [],
  "subject_required": [], "images_min": 1, "links": {"centring": ["xray_centring", "loop_centring"], "collection": ["data_collection"]}},
 {"name": "data_collection", "title": "Data collections and their results", "score": [0, 9], "classes": [], "labels": [],
  "subject_required": [], "images_min": 0,
  "links": {"centring": ["xray_centring", "loop_centring"], "diffraction": ["diffraction_class"], "result": ["outside"]}},
 {"name": "cryoem_atlas", "title": "Cryo-EM atlases", "score": [0, 9], "classes": [], "labels": [],
  "subject_required": ["session"], "images_min": 1, "links": {}},
 {"name": "cryoem_square", "title": "Cryo-EM grid squares", "score": [0, 9], "classes": [], "labels": [],
  "subject_required": ["session"], "images_min": 1, "links": {"atlas": ["cryoem_atlas"]}},
 {"name": "cryoem_hole", "title": "Cryo-EM holes", "score": [0, 9], "classes": [], "labels": [],
  "subject_required": ["session"], "images_min": 1, "links": {"square": ["cryoem_square"]}},
 {"name": "cryoem_micrograph", "title": "Cryo-EM micrographs", "score": [0, 9],
  "classes": ["good", "bad", "empty", "ice", "drift", "other"], "labels": [],
  "subject_required": ["session"], "images_min": 1, "links": {"hole": ["cryoem_hole"], "square": ["cryoem_square"]}},
 {"name": "crystal_volume", "title": "Crystal outlines and volume from rotation views", "score": null, "classes": [],
  "labels": ["crystal", "loop"], "subject_required": [], "images_min": 1,
  "links": {"centring": ["loop_centring"], "collection": ["data_collection"]}},
 {"name": "beam_centring", "title": "TEM beam-centring episodes", "score": null, "classes": ["centred", "failed", "stopped", "refused"],
  "labels": [], "subject_required": ["session"], "images_min": 0, "links": {}}
])JSON";
}

const QJsonArray &trainingCases()
{
    static const QJsonArray cases = QJsonDocument::fromJson(kCases).array();
    return cases;
}

QJsonObject trainingCase(const QString &name)
{
    for (const auto &c : trainingCases())
        if (c.toObject().value("name").toString() == name) return c.toObject();
    return {};
}

}

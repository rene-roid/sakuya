#include <algorithm>
#include <cmath>

#include "helpers.hpp"
#include "routes/routes.hpp"
#include "services/models.hpp"

using namespace sakuya;
using namespace sakuya::test;

namespace {

const std::vector<TaggerLabel>& labels() {
  static const auto all = parseLabels(
      "tag_id,name,category,count\n9999999,general,9,100\n9999998,explicit,9,100\n1,1girl,0,500\n2,solo,0,400\n"
      "3,hakurei_reimu,4,300\n4,red_bow,0,200\n");
  return all;
}
Json namesOf(const std::vector<PredictedTag>& tags) {
  Json out = Json::array();
  for (const auto& t : tags) out.push_back(t.name);
  return out;
}
bool close(double a, double b) { return std::abs(a - b) < 0.005; }

Api& api() {
  static Api& server = *new Api({registerMediaRoutes, registerSystemRoutes, registerTaggerRoutes});
  return server;
}

i64 addItem() {
  static const i64 library = addLibrary("veto");
  static int n = 0;
  return addMedia(library, "/nowhere/veto-" + std::to_string(++n) + ".png");
}

const std::vector<PredictedTag> PREDICTED = {
    {"solo", "general", 0.9}, {"simple_background", "general", 0.7}, {"white_background", "general", 0.6}, {"general", "rating", 0.8}};

int apply(i64 id, const std::vector<PredictedTag>& predicted = PREDICTED) {
  Locked lock;
  return applyPredictedTags(id, predicted);
}
/** name:source of the item's tags, sorted. */
Json detailTags(i64 id) {
  const Json detail = api().get("/api/media/" + std::to_string(id)).json();
  Json out = Json::array();
  for (const auto& t : detail.at("tags")) out.push_back(t.at("name").get<std::string>() + ":" + t.at("source").get<std::string>());
  return sorted(out);
}
void patchTags(i64 id, const Json& body) { CHECK_EQ(api().send("PATCH", "/api/media/" + std::to_string(id) + "/tags", body).status, 200); }
Json vetoes(i64 id) { return sqlOne("SELECT COUNT(*) FROM media_tag_vetoes WHERE media_id = ?", id); }

}  // namespace

TEST("reads one label per output, skipping the header, with booru categories mapped") {
  Json all = Json::array();
  for (const auto& l : labels()) all.push_back({l.name, l.category});
  CHECK_EQ(all, Json::parse(R"([["general","rating"],["explicit","rating"],["1girl","general"],["solo","general"],
                                ["hakurei_reimu","character"],["red_bow","general"]])"));
}

TEST("keeps tags at or over the threshold and the best rating, highest first") {
  const auto tags = selectTags({0.1f, 0.8f, 0.9f, 0.5f, 0.6f, 0.49f}, labels(), {0.5, 0.5});
  CHECK_EQ(namesOf(tags), Json({"1girl", "explicit", "hakurei_reimu", "solo"}));
  CHECK_EQ(tags[2].category, "character");
  CHECK(close(tags[1].confidence, 0.8));
}

TEST("always reports one rating, however unsure the model is") {
  const auto tags = selectTags({0.02f, 0.01f, 0, 0, 0, 0}, labels(), {0.35, 0.35});
  CHECK_EQ(namesOf(tags), Json({"general"}));
  CHECK_EQ(tags[0].category, "rating");
}

TEST("raw logits are squashed through a sigmoid first") {
  // 0 becomes 0.5, -5 about 0.007 and 5 about 0.993.
  const auto tags = selectTags({-5, 5, 0, -5, -5, -5}, labels(), {0.5, 0.5});
  CHECK_EQ(namesOf(tags), Json({"explicit", "1girl"}));
  CHECK(close(tags[1].confidence, 0.5));
}

TEST("the character threshold applies to character labels") {
  const std::vector<float> scores = {0.7f, 0.1f, 0.6f, 0.3f, 0.6f, 0.9f};
  CHECK_EQ(namesOf(selectTags(scores, labels(), {0.35, 0.85})), Json({"red_bow", "general", "1girl"}));
  CHECK_EQ(namesOf(selectTags(scores, labels(), {0.65, 0.5})), Json({"red_bow", "general", "hakurei_reimu"}));
}

TEST("an output longer or shorter than the label list is read up to the shorter one") {
  CHECK_EQ(namesOf(selectTags({0.9f, 0.1f, 0.7f}, labels(), {0.5, 0.5})), Json({"general", "1girl"}));
  CHECK_EQ(namesOf(selectTags({0, 0, 0, 0, 0, 0, 1, 1}, labels(), {0.5, 0.5})), Json({"general"}));
}

TEST("a removed AI tag is not added again by a retag") {
  const i64 id = addItem();
  CHECK_EQ(apply(id), 4);
  patchTags(id, {{"remove", {"simple_background", "white_background"}}});
  CHECK_EQ(apply(id), 2);
  CHECK_EQ(detailTags(id), Json({"general:ai", "solo:ai"}));
}

TEST("adding a vetoed tag again clears the veto") {
  const i64 id = addItem();
  apply(id);
  patchTags(id, {{"remove", {"simple_background"}}});
  CHECK_EQ(vetoes(id), 1);
  patchTags(id, {{"add", {"simple_background"}}});
  CHECK_EQ(vetoes(id), 0);
  apply(id);
  CHECK_EQ(detailTags(id), Json({"general:ai", "simple_background:user", "solo:ai", "white_background:ai"}));
}

TEST("removing a user tag records no veto") {
  const i64 id = addItem();
  patchTags(id, {{"add", {"my_tag"}}});
  patchTags(id, {{"remove", {"my_tag"}}});
  CHECK_EQ(vetoes(id), 0);
}

TEST("removing in bulk vetoes the AI tag on every item, and adding in bulk clears it") {
  const std::vector<i64> ids = {addItem(), addItem(), addItem()};
  for (const i64 id : ids) apply(id);
  CHECK_EQ(api().send("POST", "/api/media/tags-batch", {{"ids", ids}, {"remove", {"solo"}}}).status, 200);
  for (const i64 id : ids) {
    apply(id);
    CHECK_EQ(detailTags(id), Json({"general:ai", "simple_background:ai", "white_background:ai"}));
  }
  CHECK_EQ(api().send("POST", "/api/media/tags-batch", {{"ids", {ids[0]}}, {"add", {"solo"}}}).status, 200);
  CHECK_EQ(Json({vetoes(ids[0]), vetoes(ids[1]), vetoes(ids[2])}), Json({0, 1, 1}));
}

TEST("an item deleted while the model ran gets no tags") {
  const i64 id = addItem();
  sqlRun("DELETE FROM media WHERE id = ?", id);
  CHECK_EQ(apply(id), 0);
  CHECK_EQ(sqlOne("SELECT COUNT(*) FROM media_tags WHERE media_id = ?", id), 0);
}

TEST("tags are counted, and the item is marked as tagged") {
  const i64 id = addItem();
  apply(id, {{"counted_tag", "general", 0.5}});
  CHECK_EQ(sqlOne("SELECT usage_count FROM tags WHERE name = 'counted_tag'"), 1);
  CHECK(!sqlOne("SELECT tagged_at FROM media WHERE id = ?", id).is_null());
  apply(id, {});
  CHECK_EQ(sqlOne("SELECT usage_count FROM tags WHERE name = 'counted_tag'"), 0);
}

TEST("status without a model, and choosing another one") {
  Json status = api().get("/api/tagger/status").json();
  CHECK_EQ(status["status"], "absent");
  CHECK_EQ(status["model"], "wd-swinv2-tagger-v3");
  CHECK_EQ(Json({status["modelSizeBytes"], status["tagCount"]}), Json({nullptr, nullptr}));
  CHECK_EQ(api().get("/api/tagger/models").json().at(1),
           Json::parse(R"({"id":"wd-convnext-tagger-v3","label":"WD ConvNeXT v3","repo":"SmilingWolf/wd-convnext-tagger-v3"})"));
  const auto tagAll = api().send("POST", "/api/tagger/tag-all");
  CHECK_EQ(tagAll.status, 409);
  CHECK_EQ(tagAll.json(), Json({{"error", "Tagger model not downloaded"}}));

  writeFile(app().modelPath, "model");
  writeFile(app().modelTagsPath, "tag_id,name,category,count\n1,a,0,1\n2,b,0,1\n");
  status = api().get("/api/tagger/status").json();
  CHECK_EQ(Json({status["status"], status["modelSizeBytes"], status["tagCount"]}), Json({"ready", 5, 2}));
  CHECK_EQ(api().send("POST", "/api/tagger/download").status, 409);
  CHECK_EQ(api().send("POST", "/api/tagger/select", {{"modelId", "nope"}}).json(), Json({{"error", "Unknown model: nope"}}));
  // The files are the old model's, so they go.
  status = api().send("POST", "/api/tagger/select", {{"modelId", "wd-vit-tagger-v3"}}).json();
  CHECK_EQ(Json({status["status"], status["model"]}), Json({"absent", "wd-vit-tagger-v3"}));
  CHECK(!exists(app().modelPath) && !exists(app().modelTagsPath));
}

TEST("general tags keep the old threshold key at 35, characters start at 85, and both can be set") {
  Json all = api().get("/api/settings").json();
  CHECK_EQ(Json({all["confidence_threshold"], all["confidence_threshold_character"]}), Json({"35", "85"}));
  auto thresholds = [] {
    Locked lock;
    const auto t = confidenceThresholds();
    return Json({t.general, t.character});
  };
  CHECK_EQ(thresholds(), Json({0.35, 0.85}));
  api().send("PATCH", "/api/settings", {{"confidence_threshold", "50"}, {"confidence_threshold_character", "100"}});
  CHECK_EQ(thresholds(), Json({0.5, 1.0}));
  for (const char* bad : {"120", "0", "junk", ""}) {
    const auto refused = api().send("PATCH", "/api/settings", {{"confidence_threshold", "60"}, {"confidence_threshold_character", bad}});
    CHECK(contains(dump(refused.json().at("error")), "confidence_threshold_character"));
  }
  CHECK_EQ(thresholds(), Json({0.5, 1.0}));
}

TEST("deleting an item drops its vetoes") {
  const i64 id = addItem();
  apply(id);
  patchTags(id, {{"remove", {"solo"}}});
  CHECK_EQ(vetoes(id), 1);
  CHECK_EQ(api().send("DELETE", "/api/media/" + std::to_string(id)).status, 200);
  CHECK_EQ(vetoes(id), 0);
}

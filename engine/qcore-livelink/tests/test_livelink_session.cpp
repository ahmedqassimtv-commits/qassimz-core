#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>

#include "qcore/livelink/livelink_session.hpp"

namespace {

TEST(LiveLinkSession, CreatesLinkAndTracksConsumerEndpoints) {
  qcore::livelink::livelink_session session;
  auto id = session.create_link({
      "effectdraft",
      "filmcraft",
      "qassimz://comp/main-intro",
      qcore::livelink::link_kind::composition,
  });
  ASSERT_TRUE(id.has_value());
  EXPECT_EQ(session.active_link_count(), 1U);

  const auto consumer_links = session.links_for_consumer("filmcraft");
  ASSERT_EQ(consumer_links.size(), 1U);
  EXPECT_EQ(consumer_links[0], id.value());
  EXPECT_TRUE(session.links_for_consumer("audiodraft").empty());
}

TEST(LiveLinkSession, RejectsSelfLinkAndInvalidEndpoints) {
  qcore::livelink::livelink_session session;
  auto self = session.create_link({
      "filmcraft",
      "filmcraft",
      "qassimz://seq/1",
      qcore::livelink::link_kind::composition,
  });
  ASSERT_FALSE(self.has_value());
  EXPECT_EQ(self.error().code,
            qcore::livelink::errors::kLiveLinkSelfLinkRejected);

  auto bad_app = session.create_link({
      "BadApp!",
      "filmcraft",
      "qassimz://seq/1",
      qcore::livelink::link_kind::composition,
  });
  ASSERT_FALSE(bad_app.has_value());
  EXPECT_EQ(bad_app.error().code,
            qcore::livelink::errors::kLiveLinkInvalidEndpoint);

  auto empty_uri = session.create_link({
      "photodraft",
      "filmcraft",
      "",
      qcore::livelink::link_kind::raster_document,
  });
  ASSERT_FALSE(empty_uri.has_value());
  EXPECT_EQ(empty_uri.error().code,
            qcore::livelink::errors::kLiveLinkInvalidEndpoint);
}

TEST(LiveLinkSession, PublishesMonotonicRevisionsAndRejectsRegression) {
  qcore::livelink::livelink_session session;
  auto id = session.create_link({
      "effectdraft",
      "filmcraft",
      "qassimz://comp/lower-third",
      qcore::livelink::link_kind::composition,
  });
  ASSERT_TRUE(id.has_value());

  qcore::livelink::frame_handoff_desc f1{
      1U, 42U, 1920U, 1080U, std::size_t{1920} * std::size_t{1080} * std::size_t{4},
      "qassimz_shm_ll_1_r1"};
  ASSERT_TRUE(session.publish_handoff(id.value(), f1).has_value());

  auto snap = session.get_link(id.value());
  ASSERT_TRUE(snap.has_value());
  EXPECT_EQ(snap.value().current_revision, 1U);
  ASSERT_TRUE(snap.value().latest_handoff.has_value());
  EXPECT_EQ(snap.value().latest_handoff.value_or(qcore::livelink::frame_handoff_desc{}).frame_index,
            42U);

  qcore::livelink::frame_handoff_desc regressed{
      1U, 43U, 1920U, 1080U, std::size_t{1920} * std::size_t{1080} * std::size_t{4},
      "qassimz_shm_ll_1_r1_dup"};
  auto bad = session.publish_handoff(id.value(), regressed);
  ASSERT_FALSE(bad.has_value());
  EXPECT_EQ(bad.error().code,
            qcore::livelink::errors::kLiveLinkRevisionRegression);
}

TEST(LiveLinkSession, RejectsOversizedOrInvalidHandoffDescriptors) {
  qcore::livelink::livelink_session session;
  auto id = session.create_link({
      "photodraft",
      "pagedraft",
      "qassimz://doc/cover.qpd",
      qcore::livelink::link_kind::raster_document,
  });
  ASSERT_TRUE(id.has_value());

  qcore::livelink::frame_handoff_desc huge{
      1U, 0U, 1920U, 1080U, qcore::livelink::kMaxHandoffBytes + std::size_t{1},
      "qassimz_shm_huge"};
  auto res = session.publish_handoff(id.value(), huge);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::livelink::errors::kLiveLinkInvalidHandoff);

  qcore::livelink::frame_handoff_desc no_region{
      1U, 0U, 64U, 64U, std::size_t{64} * std::size_t{64} * std::size_t{4}, ""};
  auto res2 = session.publish_handoff(id.value(), no_region);
  ASSERT_FALSE(res2.has_value());
  EXPECT_EQ(res2.error().code,
            qcore::livelink::errors::kLiveLinkInvalidHandoff);
}

TEST(LiveLinkSession, ClosesLinkAndRejectsUnknownIds) {
  qcore::livelink::livelink_session session;
  auto id = session.create_link({
      "audiodraft",
      "filmcraft",
      "qassimz://mix/dialogue",
      qcore::livelink::link_kind::audio_mix,
  });
  ASSERT_TRUE(id.has_value());
  ASSERT_TRUE(session.close_link(id.value()).has_value());
  EXPECT_EQ(session.active_link_count(), 0U);

  auto missing = session.get_link(id.value());
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, qcore::livelink::errors::kLiveLinkNotFound);

  auto second_close = session.close_link(id.value());
  ASSERT_FALSE(second_close.has_value());
  EXPECT_EQ(second_close.error().code,
            qcore::livelink::errors::kLiveLinkNotFound);
}

TEST(LiveLinkSession, ValidatesAppTokens) {
  EXPECT_TRUE(qcore::livelink::is_valid_app_token("filmcraft"));
  EXPECT_TRUE(qcore::livelink::is_valid_app_token("qassimz-draft"));
  EXPECT_FALSE(qcore::livelink::is_valid_app_token(""));
  EXPECT_FALSE(qcore::livelink::is_valid_app_token("EffectDraft"));
  EXPECT_FALSE(qcore::livelink::is_valid_app_token("app/name"));
}

}  // namespace

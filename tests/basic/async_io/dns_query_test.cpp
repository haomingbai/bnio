#include <bnio/async_io/dns.h>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <vector>

namespace {

TEST(DnsTest, query_defaults_and_setters) {
  bnio::async_io::dns_query query("localhost", "http");
  EXPECT_EQ(query.host(), "localhost");
  EXPECT_EQ(query.service(), "http");
  EXPECT_EQ(query.address_version(),
            bnio::async_io::ip::address::version::unspecified);
  EXPECT_EQ(query.transport(), bnio::async_io::dns_transport::tcp);
  EXPECT_EQ(query.flags(), bnio::async_io::dns_query_flags::none);

  EXPECT_TRUE(query.set_host("127.0.0.1"));
  EXPECT_TRUE(query.set_port(8080));
  query.set_address_version(bnio::async_io::ip::address::version::v4);
  query.set_transport(bnio::async_io::dns_transport::udp);
  query.set_flags(bnio::async_io::dns_query_flags::numeric_host);

  EXPECT_EQ(query.host(), "127.0.0.1");
  EXPECT_EQ(query.service(), "8080");
  EXPECT_EQ(query.address_version(), bnio::async_io::ip::address::version::v4);
  EXPECT_EQ(query.transport(), bnio::async_io::dns_transport::udp);
  EXPECT_EQ(query.flags(), bnio::async_io::dns_query_flags::numeric_host);

  bnio::async_io::basic_dns_query<4, 4> small_query("toolong", "80");
  EXPECT_FALSE(small_query.valid());
  EXPECT_TRUE(small_query.set_host("host"));
  EXPECT_TRUE(small_query.valid());
}

TEST(DnsTest, query_capacity_edges_and_empty_view) {
  bnio::async_io::basic_dns_query<4, 1> query;
  EXPECT_TRUE(query.valid());
  EXPECT_EQ(query.view().host, nullptr);
  EXPECT_EQ(query.view().service, nullptr);

  EXPECT_TRUE(query.set_host(""));
  EXPECT_TRUE(query.set_service("7"));
  EXPECT_TRUE(query.valid());
  EXPECT_EQ(query.view().host, nullptr);
  EXPECT_NE(query.view().service, nullptr);

  EXPECT_FALSE(query.set_service("80"));
  EXPECT_FALSE(query.valid());
  EXPECT_TRUE(query.service().empty());
  EXPECT_EQ(query.view().service, nullptr);

  EXPECT_TRUE(query.set_service(""));
  EXPECT_TRUE(query.valid());
  EXPECT_EQ(query.view().service, nullptr);

  EXPECT_FALSE(query.set_port(80));
  EXPECT_FALSE(query.valid());
  EXPECT_TRUE(query.service().empty());

  EXPECT_TRUE(query.set_port(7));
  EXPECT_TRUE(query.valid());
  EXPECT_EQ(query.service(), "7");
}

TEST(DnsTest, query_reuses_its_own_views) {
  bnio::async_io::basic_dns_query<10, 5> query("xlocalhost", "12345");
  ASSERT_TRUE(query.set_host(query.host()));
  EXPECT_EQ(query.host(), "xlocalhost");
  ASSERT_TRUE(query.set_host(query.host().substr(1)));
  EXPECT_EQ(query.host(), "localhost");
  EXPECT_STREQ(query.view().host, "localhost");
  ASSERT_TRUE(query.set_service(query.service().substr(1, 3)));
  EXPECT_EQ(query.service(), "234");
  EXPECT_STREQ(query.view().service, "234");
  ASSERT_TRUE(query.set_service(query.service().substr(3)));
  EXPECT_EQ(query.view().service, nullptr);
  EXPECT_TRUE(query.valid());
}

TEST(DnsTest, query_rejects_embedded_nuls_and_recovers_per_field) {
  using namespace std::string_view_literals;
  using namespace bnio::async_io;
  dns_query query("127.0.0.1\0ignored"sv, "80");
  query.set_flags(dns_query_flags::numeric_host |
                  dns_query_flags::numeric_service);
  std::array<ip::endpoint, 1> endpoints{};
  std::size_t count = 1;
  EXPECT_FALSE(query.valid());
  EXPECT_TRUE(query.host().empty());
  EXPECT_EQ(query.view().host, nullptr);
  EXPECT_EQ(resolve_dns(query, dns_result_view(endpoints), count),
            std::errc::invalid_argument);
  EXPECT_EQ(count, 0u);

  EXPECT_FALSE(query.set_service("80\0"sv));
  EXPECT_TRUE(query.set_host("127.0.0.1"));
  EXPECT_FALSE(query.valid());
  EXPECT_EQ(query.view().service, nullptr);
  EXPECT_TRUE(query.set_port(443));
  EXPECT_TRUE(query.valid());
  EXPECT_EQ(query.service(), "443");
}

TEST(DnsTest, result_view) {
  using endpoint = bnio::async_io::ip::endpoint;

  std::array<endpoint, 2> static_storage{};
  bnio::async_io::dns_result_view static_view(static_storage);
  EXPECT_TRUE(static_view.valid());
  EXPECT_EQ(static_view.data(), static_storage.data());
  EXPECT_EQ(static_view.size(), static_storage.size());

  std::vector<endpoint> dynamic_storage(2);
  bnio::async_io::dns_result_view dynamic_view(dynamic_storage.data(),
                                               dynamic_storage.size());
  EXPECT_TRUE(dynamic_view.valid());
  EXPECT_EQ(dynamic_view.data(), dynamic_storage.data());
  EXPECT_EQ(dynamic_view.size(), dynamic_storage.size());
}

TEST(DnsTest, dns_category) {
  std::error_code error = bnio::async_io::make_dns_error_code(-2);
  EXPECT_EQ(error.category(), bnio::async_io::dns_category());
  EXPECT_EQ(std::string_view(error.category().name()), "bnio.dns");
  EXPECT_FALSE(error.message().empty());
}

}  // namespace

TEST(DnsTest, behavior) {
  static_assert(std::is_same_v<bnio::async_io::dns_result_view::endpoint_type,
                               bnio::async_io::ip::endpoint>);
}

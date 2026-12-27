#pragma once

#include <bexec/bexec.hpp>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace ssl_tunnel {

/**
 * Keeps connected operation states alive until the session registry is
 * destroyed.
 */
class operation_registry {
  struct operation_base {
    virtual ~operation_base() = default;
  };

 public:
  /** Connects and starts a sender while retaining its operation state. */
  template <class Sender, class Receiver>
  void start(Sender&& sender, Receiver&& receiver) {
    using operation_type = decltype(bexec::connect(std::declval<Sender>(),
                                                   std::declval<Receiver>()));
    struct holder final : operation_base {
      holder(Sender&& source, Receiver&& target)
          : operation(bexec::connect(std::forward<Sender>(source),
                                     std::forward<Receiver>(target))) {}
      operation_type operation;
    };

    auto owned = std::make_unique<holder>(std::forward<Sender>(sender),
                                          std::forward<Receiver>(receiver));
    holder* const address = owned.get();
    operations_.push_back(std::move(owned));
    bexec::start(address->operation);
  }

 private:
  std::vector<std::unique_ptr<operation_base>> operations_;
};

}  // namespace ssl_tunnel

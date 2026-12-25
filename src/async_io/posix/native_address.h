/**
 * @file native_address.h
 * @brief Selects the public socket address types for the POSIX backend.
 */

#pragma once

#include <bnio/async_io/config.h>

#if defined(BNIO_HAS_ASYNC_IO_LINUX)
#include <bnio/async_io/linux/socket_address.h>
namespace bnio::async_io {
namespace native = linux_native;
}
#elif defined(BNIO_HAS_ASYNC_IO_BSD)
#include <bnio/async_io/bsd/socket_address.h>
namespace bnio::async_io {
namespace native = bsd_native;
}
#endif

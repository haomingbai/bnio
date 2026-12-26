/**
 * @file file_factories.h
 * @brief Selects the platform file request factories.
 */

#pragma once
#ifndef BNIO_DETAIL_POSIX_IO_CONTEXT_FILE_FACTORIES_H_
#define BNIO_DETAIL_POSIX_IO_CONTEXT_FILE_FACTORIES_H_

#include <bnio/io_context/config.h>

#if defined(BNIO_HAS_IO_CONTEXT_LINUX)
#include <bnio/detail/linux/io_context_native_io/file_factories.h>
#elif defined(BNIO_HAS_IO_CONTEXT_BSD)
#include <bnio/detail/bsd/io_context_native_io/file_factories.h>
#endif

#endif  // BNIO_DETAIL_POSIX_IO_CONTEXT_FILE_FACTORIES_H_

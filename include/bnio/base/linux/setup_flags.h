/**
 * @file setup_flags.h
 * @brief liburing setup flag values supported by the system headers.
 */

#pragma once
#ifndef BNIO_BASE_LINUX_SETUP_FLAGS_H_
#define BNIO_BASE_LINUX_SETUP_FLAGS_H_

#include <bnio/base/config.h>

#if defined(BNIO_HAS_BASE_LINUX)

#include <bnio/base/linux/liburing.h>

namespace bnio::base {

/**
 * IORING_SETUP_COOP_TASKRUN, or zero when the system headers omit it.
 *
 * @see io_uring_setup(2)
 */
#ifdef IORING_SETUP_COOP_TASKRUN
inline constexpr unsigned io_uring_setup_coop_taskrun =
    IORING_SETUP_COOP_TASKRUN;
#else
inline constexpr unsigned io_uring_setup_coop_taskrun = 0;
#endif

/**
 * IORING_SETUP_SINGLE_ISSUER, or zero when the system headers omit it.
 *
 * @see io_uring_setup(2)
 */
#ifdef IORING_SETUP_SINGLE_ISSUER
inline constexpr unsigned io_uring_setup_single_issuer =
    IORING_SETUP_SINGLE_ISSUER;
#else
inline constexpr unsigned io_uring_setup_single_issuer = 0;
#endif

/**
 * IORING_SETUP_DEFER_TASKRUN, or zero when the system headers omit it.
 *
 * Defers kernel task work execution until the ring enters the kernel to get
 * events. Requires IORING_SETUP_SINGLE_ISSUER and is incompatible with
 * IORING_SETUP_SQPOLL.
 *
 * @see io_uring_setup(2)
 */
#ifdef IORING_SETUP_DEFER_TASKRUN
inline constexpr unsigned io_uring_setup_defer_taskrun =
    IORING_SETUP_DEFER_TASKRUN;
#else
inline constexpr unsigned io_uring_setup_defer_taskrun = 0;
#endif

/**
 * IORING_SETUP_TASKRUN_FLAG, or zero when the system headers omit it.
 *
 * Instructs the kernel to set IORING_SQ_TASKRUN in the SQ flags ring when
 * cooperative or deferred task work is pending, so userspace can detect
 * pending completions without an unconditional io_uring_enter. Requires
 * IORING_SETUP_COOP_TASKRUN or IORING_SETUP_DEFER_TASKRUN.
 *
 * @see io_uring_setup(2)
 */
#ifdef IORING_SETUP_TASKRUN_FLAG
inline constexpr unsigned io_uring_setup_taskrun_flag =
    IORING_SETUP_TASKRUN_FLAG;
#else
inline constexpr unsigned io_uring_setup_taskrun_flag = 0;
#endif

/**
 * IORING_SETUP_R_DISABLED, or zero when the system headers omit it.
 *
 * @see io_uring_setup(2)
 */
#ifdef IORING_SETUP_R_DISABLED
inline constexpr unsigned io_uring_setup_r_disabled = IORING_SETUP_R_DISABLED;
#else
inline constexpr unsigned io_uring_setup_r_disabled = 0;
#endif

}  // namespace bnio::base

#endif  // defined(BNIO_HAS_BASE_LINUX)

#endif  // BNIO_BASE_LINUX_SETUP_FLAGS_H_

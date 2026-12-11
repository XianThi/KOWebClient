#pragma once

// Asio standalone (Boost gerektirmez). Tanımlar proje ayarlarında da mevcuttur.
#ifndef ASIO_STANDALONE
#define ASIO_STANDALONE
#endif

#include <asio.hpp>

using Strand = asio::strand<asio::io_context::executor_type>;

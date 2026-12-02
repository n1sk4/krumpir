#pragma once

// A fake `krumpir serve` in this process, for the tests of the model and of the pages that read it.
#include <asio.hpp>
#include <atomic>
#include <functional>
#include <string>
#include <system_error>
#include <thread>

#include "service.hpp"

// Answers connections one at a time, line by line, with `reply(request)`; a null reply sends
// nothing. With `drop` set, the next request closes the connection instead (and clears it).
class FakeServer
{
public:
  std::atomic<int> accepted{0};
  std::atomic<bool> drop{false};

  explicit FakeServer(std::function<krumpir::json(const krumpir::json &)> reply)
      : acceptor_(io_, asio::ip::tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0)),
        thread_([this, reply] {
          for (;;) {
            std::error_code ec;
            asio::ip::tcp::socket sock(io_);
            acceptor_.accept(sock, ec);
            if (ec || done_) {
              break;
            }
            accepted++;
            asio::streambuf buf;
            while (!ec) {
              std::size_t n = asio::read_until(sock, buf, '\n', ec);
              if (ec || drop.exchange(false)) {
                break;
              }
              std::string line(asio::buffers_begin(buf.data()),
                               asio::buffers_begin(buf.data()) + static_cast<std::ptrdiff_t>(n));
              buf.consume(n);
              krumpir::json r = reply(krumpir::json::parse(line));
              if (!r.is_null()) {
                asio::write(sock, asio::buffer(r.dump() + "\n"), ec);
              }
            }
          }
        })
  {
  }
  ~FakeServer()
  {
    done_ = true;
    std::error_code ec;
    asio::ip::tcp::socket wake(io_); // out of accept
    wake.connect(acceptor_.local_endpoint(), ec);
    thread_.join();
  }
  std::string address() const
  {
    return "127.0.0.1:" + std::to_string(acceptor_.local_endpoint().port());
  }

private:
  std::atomic<bool> done_{false};
  asio::io_context io_;
  asio::ip::tcp::acceptor acceptor_;
  std::thread thread_;
};

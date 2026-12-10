// Loopback fixture for the JVM receiver. Use the Linux channel, offer and
// pack writer rather than a second JSSE implementation as the reference.
#include "channel.h"
#include "protocol.h"
#include "pack.h"
#include <arpa/inet.h>
#include <signal.h>
#include <unistd.h>
#include <ctime>
#include <iostream>

int main() {
  using namespace tureen::pairing;
  signal(SIGPIPE, SIG_IGN);
  alarm(30);
  std::string error;
  auto host = identity("host", error);
  int listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t len = sizeof addr;
  if (!host || bind(listener, reinterpret_cast<sockaddr *>(&addr), len) ||
      listen(listener, 1) || getsockname(listener, reinterpret_cast<sockaddr *>(&addr), &len)) return 1;
  Offer offer{host->pin, random_id(), "127.0.0.1:" + std::to_string(ntohs(addr.sin_port)), "app", time(nullptr)+120};
  Invitation proof(offer);
  if (offer.secret.empty()) return 2;
  std::cout << offer.encode() << std::endl; // private pipe to test client; never logged
  int fd = accept(listener, nullptr, nullptr);
  close(listener);
  if (fd < 0) return 3;
  timeout(fd, 5);
  auto enroll = handshake(*host, fd, true, [](auto &) { return true; });
  std::string msg;
  if (!enroll || !enroll->receive(msg, 32) || !proof.consume(msg, time(nullptr)) ||
      !grant("host", offer.project, enroll->pin) || !enroll->send("paired")) return 4;
  enroll.reset(); close(fd);

  std::string port;
  if (!std::getline(std::cin, port)) return 5;
  fd = tcp("127.0.0.1:" + port, false);
  auto session = handshake(*host, fd, false, [&](auto &pin) { return trusted("host", offer.project, pin); });
  if (!session || !session->send(offer.project)) return 6;
  for (std::string seq : {"1", "2"}) {
    using namespace tureen::pack;
    auto pack = write("app", {{"index.html", Encoding::Stored, "test", 4, std::string(32, 'i')},
                              {"a.css", Encoding::Stored, seq, 1, std::string(32, 'c')}}, error);
    if (!pack || !session->send(seq) || !session->send(*pack) || !session->receive(msg, 20) || msg != seq ||
        !session->send("ping") || !session->receive(msg, 4) || msg != "pong") return 7;
  }
  return revoke("host", offer.project, session->pin) && session->send("revoked") ? 0 : 8;
}

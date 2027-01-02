#pragma once

#include <QString>

// Letting other computers at home use the server: this PC's address, a key, and Windows' firewall.
namespace PdNetwork {

// this PC's address on the home network ("192.168.1.20"); empty without one
[[nodiscard]] QString homeAddress();
// what to listen on to be reached from there; a test only listens on this PC, so Windows asks nothing
[[nodiscard]] QString everywhere();
// a new API key nobody can guess
[[nodiscard]] QString newKey();

// whether Paddock's rule for this port is in Windows' firewall (blocking, needs no administrator rights)
[[nodiscard]] bool firewallIsOpen(int port);
// Adds it. Windows asks for administrator rights, so only after a click that needs it: Paddock starts itself
// once more with kFirewallFlag for just this, and itself keeps running without them. Blocking.
bool openFirewall(int port, QString* error);
inline constexpr const char* kFirewallFlag = "--open-firewall";
// what that second, elevated Paddock does; returns its exit code
int runFirewallHelper(int port);

} // namespace PdNetwork

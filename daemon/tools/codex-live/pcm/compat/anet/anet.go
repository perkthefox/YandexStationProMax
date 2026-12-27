// Package anet provides exactly the two methods used by Pion transport/v5.
// Android 9 uses the standard net package. No reference to net's private
// zone cache and no Android 11+ workaround are needed on this target.
package anet

import "net"

func Interfaces() ([]net.Interface, error)                           { return net.Interfaces() }
func InterfaceAddrsByInterface(i *net.Interface) ([]net.Addr, error) { return i.Addrs() }

// Command mockdns serves a local test zone over UDP.
package main

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"io"
	"net"
	"os"
	"os/signal"
	"sync"
	"syscall"
	"time"
)

func main() {
	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	code := run(ctx, os.Args[1:], os.Stderr)
	stop()
	os.Exit(code)
}

func run(ctx context.Context, args []string, stderr io.Writer) int {
	flags := flag.NewFlagSet("mockdns", flag.ContinueOnError)
	flags.SetOutput(stderr)
	listen := flags.String("listen", "127.0.0.1:53", "UDP listen address")
	path := flags.String("zone", "", "path to the test zone file")
	if err := flags.Parse(args); err != nil {
		if errors.Is(err, flag.ErrHelp) {
			return 0
		}
		return 2
	}
	if *path == "" || *listen == "" || flags.NArg() != 0 {
		fmt.Fprintln(stderr, "usage: mockdns [-listen HOST:PORT] -zone FILE")
		return 2
	}
	if err := runServer(ctx, *listen, *path); err != nil {
		fmt.Fprintln(stderr, "mockdns:", err)
		return 1
	}
	return 0
}

func runServer(ctx context.Context, listen, path string) error {
	file, err := os.Open(path)
	if err != nil {
		return err
	}
	z, readErr := readZone(file)
	closeErr := file.Close()
	if readErr != nil {
		return fmt.Errorf("%s: %w", path, readErr)
	}
	if closeErr != nil {
		return closeErr
	}
	conn, err := (&net.ListenConfig{}).ListenPacket(ctx, "udp", listen)
	if err != nil {
		return err
	}
	return serve(ctx, conn, z)
}

// serve owns conn. The receive buffer and the number of outstanding timers
// are bounded even if a client repeatedly asks for a slow record.
func serve(ctx context.Context, conn net.PacketConn, z zone) (err error) {
	ctx, cancel := context.WithCancel(ctx)
	closed := make(chan error, 1)
	context.AfterFunc(ctx, func() {
		closed <- conn.Close()
	})
	var workers sync.WaitGroup
	defer func() {
		cancel()
		closeErr := <-closed
		workers.Wait()
		if err == nil && closeErr != nil && !errors.Is(closeErr, net.ErrClosed) {
			err = closeErr
		}
	}()
	pending := make(chan struct{}, 256)
	var packet [udpLimit + 1]byte
	for {
		n, peer, err := conn.ReadFrom(packet[:])
		if err != nil {
			if ctx.Err() != nil {
				return nil
			}
			return err
		}
		if n > udpLimit {
			continue
		}
		reply, delay := z.reply(packet[:n])
		if reply == nil {
			continue
		}
		if delay == 0 {
			// A failed datagram send is equivalent to packet loss.
			_, _ = conn.WriteTo(reply, peer)
			continue
		}
		select {
		case pending <- struct{}{}:
			workers.Add(1)
			go func() {
				defer workers.Done()
				defer func() { <-pending }()
				timer := time.NewTimer(delay)
				defer timer.Stop()
				select {
				case <-ctx.Done():
				case <-timer.C:
					_, _ = conn.WriteTo(reply, peer)
				}
			}()
		default:
			// Discard only delayed traffic when the timer budget is full.
		}
	}
}

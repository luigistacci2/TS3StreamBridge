package main

import (
	"context"
	"flag"
	"fmt"
	"log"
	"os"
	"time"

	teamspeak "github.com/honeybbq/teamspeak-go"
	"github.com/honeybbq/teamspeak-go/client"
	"github.com/honeybbq/teamspeak-go/identity"
	"github.com/honeybbq/teamspeak-go/stream"
)

func main() {
	addr := flag.String("addr", os.Getenv("TS3SB_LIVE_ADDR"), "TS6 server address (or set TS3SB_LIVE_ADDR)")
	nick := flag.String("nick", "TS3SBProbe", "Nickname")
	pass := flag.String("pass", "", "Optional server password")
	wait := flag.Duration("wait", 3*time.Second, "Wait duration for stream discovery")
	flag.Parse()

	if *addr == "" {
		fmt.Fprintln(os.Stderr, "Usage: probe -addr <host:port> (or set TS3SB_LIVE_ADDR)")
		os.Exit(2)
	}

	ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
	defer cancel()

	id, err := identity.Generate(ctx, 8)
	if err != nil {
		log.Fatalf("generate identity: %v", err)
	}

	opts := []client.Option{}
	if *pass != "" {
		opts = append(opts, client.WithServerPassword(*pass))
	}

	c, err := client.New(id, *addr, *nick, opts...)
	if err != nil {
		log.Fatalf("client.New: %v", err)
	}

	s := stream.New(c, stream.Options{})
	s.OnStarted(func(info stream.Info) {
		fmt.Printf("STREAM_DISCOVERED id=%s clid=%d name=%q audio=%v source=%v transport=%v viewers=%v\n",
			info.ID, info.ClientID, info.Name, info.Audio, info.Source, info.Transport, info.Viewers)
	})
	s.OnError(func(err error) {
		fmt.Fprintf(os.Stderr, "STREAM_ERROR: %v\n", err)
	})

	if err := c.Connect(ctx); err != nil {
		log.Fatalf("connect %s: %v", *addr, err)
	}
	defer func() {
		dctx, dcancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer dcancel()
		_ = s.Close(dctx)
		_ = c.DisconnectWithMessage(dctx, "Probe complete")
	}()

	// Immediately silence voice & hardware so we never interfere with audio.
	tVal, fVal := true, false
	awayMsg := "TS3StreamBridge Probe"
	if err := c.UpdateClient(ctx, teamspeak.ClientUpdateOptions{
		IsInputMuted:      &tVal,
		IsOutputMuted:     &tVal,
		HasInputHardware:  &fVal,
		HasOutputHardware: &fVal,
		IsAway:            &tVal,
		AwayMessage:       &awayMsg,
	}); err != nil {
		fmt.Fprintf(os.Stderr, "warn UpdateClient: %v\n", err)
	}

	if err := c.WaitView(ctx); err != nil {
		log.Fatalf("WaitView: %v", err)
	}
	_ = c.SubscribeAllChannels(ctx)

	caps := c.ServerCapabilities()
	fmt.Printf("CONNECTED clid=%d uid=%s\n", c.ClientID(), c.UID())
	fmt.Printf("SERVER version=%q family=%v uid_algo=%v extensions=%v stream_p2p=%v\n",
		caps.Version, caps.Family, caps.UIDAlgorithm, caps.Extensions, s.Supported())

	view := c.View()
	channels := view.Channels()
	fmt.Printf("CHANNELS count=%d\n", len(channels))
	for _, ch := range channels {
		fmt.Printf("  CH id=%d parent=%d name=%q\n", ch.ID, ch.ParentID, ch.Name)
	}
	clients := view.Clients()
	fmt.Printf("CLIENTS count=%d\n", len(clients))
	for _, cl := range clients {
		streaming := false
		if cl.IsStreaming != nil {
			streaming = *cl.IsStreaming
		}
		fmt.Printf("  CL clid=%d ch=%d nick=%q streaming=%v type=%v\n",
			cl.ID, cl.ChannelID, cl.Nickname, streaming, cl.Type)
	}

	time.Sleep(*wait)
	streams := s.List()
	fmt.Printf("STREAMS_LIST count=%d\n", len(streams))
	for _, info := range streams {
		fmt.Printf("  ST id=%s clid=%d name=%q audio=%v\n", info.ID, info.ClientID, info.Name, info.Audio)
	}
}

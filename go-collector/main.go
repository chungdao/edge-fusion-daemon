package main

import (
	"encoding/json"
	"fmt"
	"log"
	"net"
	"net/http"
	"sync"
)

type TelemetryPacket struct {
	Type         string  `json:"type"`
	ObjectID     int     `json:"object_id,omitempty"`
	SkewMs       int64   `json:"skew_ms,omitempty"`
	SpeedMps     float64 `json:"speed_mps,omitempty"`
	Alert        bool    `json:"alert,omitempty"`
	UptimeSec    uint64  `json:"uptime_sec,omitempty"`
	RssKB        uint64  `json:"rss_kb,omitempty"`
	LidarDropped uint64  `json:"lidar_dropped,omitempty"`
	FusedTotal   uint64  `json:"fused_total,omitempty"`
}

var (
	mu         sync.RWMutex
	lastHealth TelemetryPacket
	alertCount uint64
)

func main() {
	udpAddr, err := net.ResolveUDPAddr("udp", ":9090")
	if err != nil {
		log.Fatal(err)
	}
	conn, err := net.ListenUDP("udp", udpAddr)
	if err != nil {
		log.Fatal(err)
	}
	defer conn.Close()

	go func() {
		buf := make([]byte, 2048)
		for {
			n, _, err := conn.ReadFromUDP(buf)
			if err != nil {
				continue
			}
			var pkt TelemetryPacket
			if err := json.Unmarshal(buf[:n], &pkt); err != nil {
				continue
			}
			mu.Lock()
			if pkt.Type == "health" {
				lastHealth = pkt
			} else if pkt.Type == "track" && pkt.Alert {
				alertCount++
				log.Printf("[FLEET ALERT] Stopped vehicle ID=%d (skew=%dms)", pkt.ObjectID, pkt.SkewMs)
			}
			mu.Unlock()
		}
	}()

	http.HandleFunc("/healthz", func(w http.ResponseWriter, r *http.Request) {
		mu.RLock()
		defer mu.RUnlock()
		w.Header().Set("Content-Type", "application/json")
		_ = json.NewEncoder(w).Encode(map[string]any{
			"status":      "ok",
			"alert_count": alertCount,
			"edge_health": lastHealth,
		})
	})

	fmt.Println("[go-collector] Listening UDP :9090 and HTTP :8080/healthz")
	log.Fatal(http.ListenAndServe(":8080", nil))
}

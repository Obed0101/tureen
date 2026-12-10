// Independent client probe; use the SDK transport, not raw JSON-RPC frames.
package main

import (
	"context"
	"encoding/json"
	"fmt"
	"os"
	"os/exec"
	"runtime/debug"
	"slices"
	"time"

	"github.com/modelcontextprotocol/go-sdk/mcp"
)

func probe(ctx context.Context, binary string) error {
	client := mcp.NewClient(&mcp.Implementation{Name: "tureen-ci", Version: "1"}, nil)
	session, err := client.Connect(ctx, &mcp.CommandTransport{Command: exec.CommandContext(ctx, binary, "mcp", "serve", "--stdio")}, nil)
	if err != nil {
		return err
	}
	defer session.Close()
	list, err := session.ListTools(ctx, nil)
	if err != nil {
		return err
	}
	const tool = "tureen_session_list"
	if !slices.ContainsFunc(list.Tools, func(t *mcp.Tool) bool { return t.Name == tool }) {
		return fmt.Errorf("%s not advertised", tool)
	}
	result, err := session.CallTool(ctx, &mcp.CallToolParams{Name: tool, Arguments: map[string]any{}})
	if err != nil {
		return err
	}
	body, _ := result.StructuredContent.(map[string]any)
	if _, ok := body["sessions"].([]any); result.IsError || !ok {
		return fmt.Errorf("invalid %s result", tool)
	}
	if info, ok := debug.ReadBuildInfo(); ok {
		for _, dep := range info.Deps {
			if dep.Path == "github.com/modelcontextprotocol/go-sdk" {
				return json.NewEncoder(os.Stdout).Encode(map[string]any{
					"client": dep.Path, "version": dep.Version, "protocol": session.InitializeResult().ProtocolVersion,
					"tools": len(list.Tools), "tool": tool, "passed": true,
				})
			}
		}
	}
	return fmt.Errorf("missing SDK build metadata")
}

func main() {
	ctx, cancel := context.WithTimeout(context.Background(), 30*time.Second)
	defer cancel()
	if err := probe(ctx, os.Args[1]); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

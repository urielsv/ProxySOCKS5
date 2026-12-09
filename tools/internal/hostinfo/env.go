package hostinfo

import (
	"context"
	"debug/buildinfo"
	"debug/elf"
	"fmt"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"syscall"
	"time"
)

// EnvOptions identifies the live processes and the runner's configuration.
type EnvOptions struct {
	ProxyPID, GenPID, MockPID   int
	Settings, Profile, Topology string
	Compiler                    string
	Overrides                   []string
}

type gitEnv struct {
	Commit string `json:"commit"`
	Branch string `json:"branch"`
	Dirty  bool   `json:"dirty"`
}

type processEnv struct {
	PID        int     `json:"pid,omitempty"`
	CPUSet     string  `json:"cpuset,omitempty"`
	Nofile     *Nofile `json:"rlimit_nofile,omitempty"`
	Version    string  `json:"version,omitempty"`
	Go         string  `json:"go,omitempty"`
	GOMAXPROCS int     `json:"gomaxprocs,omitempty"`
}

type proxyEnv struct {
	processEnv
	BuildProfile string         `json:"build_profile,omitempty"`
	Compiler     string         `json:"compiler,omitempty"`
	Settings     map[string]any `json:"settings,omitempty"`
}

type hostEnv struct {
	OS             string `json:"os"`
	Kernel         string `json:"kernel,omitempty"`
	Distro         string `json:"distro,omitempty"`
	Model          string `json:"cpu_model,omitempty"`
	Physical       int    `json:"cores_physical,omitempty"`
	Threads        int    `json:"threads,omitempty"`
	Governor       string `json:"cpu_governor,omitempty"`
	SMT            *bool  `json:"smt,omitempty"`
	RAM            uint64 `json:"ram_bytes,omitempty"`
	Virtualization string `json:"virtualization,omitempty"`
}

type topologyEnv struct {
	Kind string `json:"kind,omitempty"`
	Link string `json:"link,omitempty"`
	MTU  int    `json:"mtu,omitempty"`
}

// Env contains observed host and process information and runner metadata.
type Env struct {
	Started     time.Time      `json:"started_utc"`
	Git         *gitEnv        `json:"git,omitempty"`
	Proxy       proxyEnv       `json:"proxy"`
	Generator   processEnv     `json:"generator"`
	Mock        processEnv     `json:"mock"`
	Host        hostEnv        `json:"host"`
	Topology    topologyEnv    `json:"topology"`
	Sysctl      map[string]any `json:"sysctl"`
	Overrides   []string       `json:"overrides,omitempty"`
	Development bool           `json:"development"`
}

// CaptureEnv queries the running host. Unavailable optional fields are omitted.
func CaptureEnv(ctx context.Context, o EnvOptions) (Env, error) {
	env := Env{
		Started: time.Now().UTC(), Host: captureHost(ctx), Sysctl: captureSysctl(ctx, "", runtime.GOOS),
		Topology: topologyEnv{Kind: o.Topology}, Overrides: o.Overrides,
		Development: runtime.GOOS == "darwin",
	}
	if commit := command(ctx, "git", "rev-parse", "HEAD"); commit != "" {
		status, err := exec.CommandContext(ctx, "git", "status", "--porcelain").Output()
		if err != nil {
			return Env{}, fmt.Errorf("capture git status: %w", err)
		}
		env.Git = &gitEnv{Commit: commit, Branch: command(ctx, "git", "branch", "--show-current"), Dirty: len(status) != 0}
	}
	if o.GenPID == 0 {
		o.GenPID = os.Getpid()
	}
	env.Proxy = proxyEnv{
		processEnv: captureProcess(o.ProxyPID), BuildProfile: o.Profile,
		Compiler: compilerVersion(ctx, o.Compiler),
	}
	if o.Settings != "" {
		settings, err := readSettings(o.Settings)
		if err != nil {
			return Env{}, err
		}
		env.Proxy.Settings = settings
	}
	if recorded := proxyCompiler(o.ProxyPID); recorded != "" {
		env.Proxy.Compiler = recorded
	}
	env.Generator = captureProcess(o.GenPID)
	env.Mock = captureProcess(o.MockPID)
	if o.Topology == "single-host" || o.Topology == "loopback" {
		if interfaces, err := net.Interfaces(); err == nil {
			for _, iface := range interfaces {
				if iface.Flags&net.FlagLoopback != 0 {
					env.Topology.Link, env.Topology.MTU = "loopback", iface.MTU
					break
				}
			}
		}
	}
	return env, nil
}

func proxyCompiler(pid int) string {
	if pid <= 0 || runtime.GOOS != "linux" {
		return ""
	}
	file, err := elf.Open(filepath.Join("/proc", strconv.Itoa(pid), "exe"))
	if err != nil {
		return ""
	}
	defer file.Close()
	comment := file.Section(".comment")
	if comment == nil || comment.Size > 4096 {
		return ""
	}
	data, err := comment.Data()
	if err != nil {
		return ""
	}
	for _, text := range strings.Split(string(data), "\x00") {
		if strings.HasPrefix(text, "clang version ") || strings.HasPrefix(text, "GCC: ") {
			return text
		}
	}
	return ""
}

func compilerVersion(ctx context.Context, compiler string) string {
	args := strings.Fields(compiler)
	if len(args) == 0 {
		args = []string{"cc"}
	}
	first, _, _ := strings.Cut(command(ctx, args[0], append(args[1:], "--version")...), "\n")
	return first
}

func captureProcess(pid int) processEnv {
	p := processEnv{PID: pid}
	if pid <= 0 {
		return p
	}
	dir := filepath.Join("/proc", strconv.Itoa(pid))
	p.CPUSet = lineValue(readText(filepath.Join(dir, "status")), "Cpus_allowed_list:")
	p.Nofile = ProcessNofile("", pid)
	if pid == os.Getpid() {
		p.Go, p.GOMAXPROCS = runtime.Version(), runtime.GOMAXPROCS(0)
		if p.Nofile == nil {
			var limit syscall.Rlimit
			if syscall.Getrlimit(syscall.RLIMIT_NOFILE, &limit) == nil {
				p.Nofile = &Nofile{Soft: strconv.FormatUint(limit.Cur, 10), Hard: strconv.FormatUint(limit.Max, 10)}
			}
		}
		exe, err := os.Executable()
		if err == nil {
			setBuildInfo(&p, exe)
		}
	} else {
		setBuildInfo(&p, filepath.Join(dir, "exe"))
		for _, field := range strings.Split(readText(filepath.Join(dir, "environ")), "\x00") {
			if raw, ok := strings.CutPrefix(field, "GOMAXPROCS="); ok {
				p.GOMAXPROCS, _ = strconv.Atoi(raw)
				break
			}
		}
	}
	return p
}

func setBuildInfo(p *processEnv, path string) {
	if info, err := buildinfo.ReadFile(path); err == nil {
		p.Go = info.GoVersion
		for _, setting := range info.Settings {
			if setting.Key == "vcs.revision" {
				p.Version = setting.Value
				break
			}
		}
	}
}

func captureHost(ctx context.Context) hostEnv {
	host := hostEnv{OS: runtime.GOOS, Kernel: command(ctx, "uname", "-r")}
	switch runtime.GOOS {
	case "linux":
		host.Distro = strings.Trim(lineValue(readText("/etc/os-release"), "PRETTY_NAME="), "\"")
		cpu := readText("/proc/cpuinfo")
		host.Model = cpuField(cpu, "model name")
		if host.Model == "" {
			host.Model = command(ctx, "uname", "-m")
		}
		ids := make(map[[2]string]struct{})
		for _, entry := range strings.Split(cpu, "\n\n") {
			if !strings.HasPrefix(entry, "processor") {
				continue
			}
			host.Threads++
			pkg := cpuField(entry, "physical id")
			core := cpuField(entry, "core id")
			if pkg != "" && core != "" {
				ids[[2]string{pkg, core}] = struct{}{}
			}
		}
		host.Physical = len(ids)
		if fields := strings.Fields(lineValue(readText("/proc/meminfo"), "MemTotal:")); len(fields) >= 1 {
			if kib, err := strconv.ParseUint(fields[0], 10, 54); err == nil {
				host.RAM = kib * 1024
			}
		}
		host.Governor = readText("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor")
		host.SMT = boolFlag(readText("/sys/devices/system/cpu/smt/active"))
		host.Virtualization = command(ctx, "systemd-detect-virt")
		if host.Virtualization == "" {
			host.Virtualization = readText("/sys/hypervisor/type")
		}
	case "darwin":
		host.Distro = "macOS " + command(ctx, "sw_vers", "-productVersion")
		host.Model = command(ctx, "sysctl", "-n", "machdep.cpu.brand_string")
		host.Threads, _ = strconv.Atoi(command(ctx, "sysctl", "-n", "hw.logicalcpu"))
		host.Physical, _ = strconv.Atoi(command(ctx, "sysctl", "-n", "hw.physicalcpu"))
		if ram, err := strconv.ParseUint(command(ctx, "sysctl", "-n", "hw.memsize"), 10, 64); err == nil {
			host.RAM = ram
		}
		if host.Physical > 0 && host.Threads > 0 {
			active := host.Threads > host.Physical
			host.SMT = &active
		}
		if command(ctx, "sysctl", "-n", "kern.hv_vmm_present") == "1" {
			host.Virtualization = "virtual-machine"
		}
	}
	return host
}

func cpuField(entry, key string) string {
	for _, line := range strings.Split(entry, "\n") {
		name, value, _ := strings.Cut(line, ":")
		if strings.TrimSpace(name) == key {
			return strings.TrimSpace(value)
		}
	}
	return ""
}

func boolFlag(value string) *bool {
	value = strings.TrimSpace(value)
	if value != "0" && value != "1" {
		return nil
	}
	active := value == "1"
	return &active
}

func captureSysctl(ctx context.Context, root, platform string) map[string]any {
	values := make(map[string]any)
	switch platform {
	case "linux":
		for _, key := range []string{"fs.file-max", "fs.nr_open", "fs.file-nr", "net.core.somaxconn",
			"net.ipv4.tcp_max_syn_backlog", "net.ipv4.ip_local_port_range", "net.ipv4.tcp_tw_reuse",
			"net.ipv4.tcp_syncookies", "net.ipv4.tcp_rmem", "net.ipv4.tcp_wmem"} {
			if value := readText(filepath.Join(rootDir(root), "proc/sys", strings.ReplaceAll(key, ".", "/"))); value != "" {
				values[key] = numericValue(value)
			}
		}
	case "darwin":
		for _, key := range []string{"kern.maxfiles", "kern.maxfilesperproc", "kern.ipc.somaxconn",
			"net.inet.ip.portrange.first", "net.inet.ip.portrange.last", "net.inet.tcp.msl"} {
			if value := command(ctx, "sysctl", "-n", key); value != "" {
				values[key] = numericValue(value)
			}
		}
	}
	return values
}

func command(ctx context.Context, name string, args ...string) string {
	out, err := exec.CommandContext(ctx, name, args...).Output()
	// systemd-detect-virt returns 1 and prints "none" on a physical host.
	if err != nil && !(name == "systemd-detect-virt" && strings.TrimSpace(string(out)) == "none") {
		return ""
	}
	return strings.TrimSpace(string(out))
}

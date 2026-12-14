extends Node3D
## RiderCore rider simulator: one 64-byte packet (common/rider_proto.h) per 100 Hz physics tick.
## RIDE: controllable bike / e-trike. CRASH: a RigidBody3D tumbled by Godot physics, with the
## IMU measured from that body. COLLISION: upright stop in 0.08-0.25 s.
## Target: env RIDERCORE_HOST, else config.cfg (git-ignored), else localhost. No IP on screen.

const G := 9.81
const MAGIC := 0x45444952            # bytes "RIDE" on the wire
const PROTO_VER := 1
const TAG_NORMAL := 0
const TAG_POTHOLE := 1
const TAG_HARD_BRAKE := 2
const TAG_CRASH := 4
const TAG_SPEED_HUMP := 5
const TAG_ROUGH_ROAD := 6
const TAG_FRONTAL := 7
const TAG_NAMES := {0: "normal", 1: "pothole", 2: "hard brake", 4: "crash", 5: "speed hump",
	6: "rough road", 7: "frontal collision"}
const START_LAT := 14.5826           # public landmark (Rizal Park, Manila) - never a home address
const START_LON := 120.9787
const ROAD_LEN := 3000.0
const ROAD_W := 12.0
const ROUGH_START := 1200.0          # gravel / broken-asphalt stretch
const ROUGH_END := 1600.0
const WHEELBASE := 1.3
const IMU_RANGE_G := 16.0            # real accelerometers saturate around +/-16 g
const GYRO_RANGE_DPS := 2000.0       # ... and gyros around +/-2000 deg/s
const MAX_SPEED := 25.0              # 90 km/h
const ACCEL := 3.0
const BRAKE := 8.8                   # ~0.9 g: hard braking
const MAX_LEAN := 35.0
const TRIKE_MAX_STEER := 0.35        # rad

enum Mode { RIDE, CRASH, COLLISION }

var host := "localhost"
var port := 5005
var using_config := false
var udp := PacketPeerUDP.new()
var seq := 0
var tick := 0
var sent := 0

var mode := Mode.RIDE
var trike := false
var blind := false
var pos := Vector3.ZERO
var yaw := 0.0                       # rad, positive = turned left (counter-clockwise from above)
var speed := 0.0
var prev_speed := 0.0
var lean := 0.0                      # deg, positive = leaning right
var steer := 0.0                     # rad (e-trike only)
var tag := TAG_NORMAL                # ground-truth label (evaluation only; zeroed in blind mode)
var tag_until_tick := 0
var lat := START_LAT
var lon := START_LON
var last_vehicle_pos := Vector3.ZERO
var last_speed := 0.0
var last_lean := 0.0

var bumps: Array = []                # active bumps: [start_tick, ticks, amp_g, pitch_dps]
var potholes: Array = []             # [distance_m, lateral_x]
var humps: Array = []                # distance_m
var signs: Array = []                # [post position, node, upright rotation, knocked down]

var collision_t := 0
var collision_v0 := 0.0
var collision_ticks := 15
var collision_travel := 0.0
var collision_stop := INF
const TRIKE_FRONT := 1.2             # m from the e-trike's centre to its headlight
const TRIKE_BARRIER_AT := 1.6        # X barrier distance for the e-trike (its nose is longer)

var bike: Node3D
var rb: RigidBody3D
var prev_vel := Vector3.ZERO
var cam: Camera3D
var cam_ready := false
var hud: Label
var barrier: Node3D

var rec: FileAccess = null
var rec_path := ""
var rng := RandomNumberGenerator.new()


func _ready() -> void:
	Engine.physics_ticks_per_second = 100
	rng.seed = 42                      # same road layout every run
	_load_config()
	var ip4 := IP.resolve_hostname(host, IP.TYPE_IPV4)   # Windows may resolve localhost to IPv6 first
	udp.set_dest_address(ip4 if ip4 != "" else host, port)
	_build_world()
	_spawn_vehicle()
	_build_hud()


func _load_config() -> void:
	# 1st choice: env vars from the launching terminal (never written to disk).
	var env_host := OS.get_environment("RIDERCORE_HOST")
	if env_host != "":
		host = env_host
		var env_port := OS.get_environment("RIDERCORE_PORT")
		if env_port.is_valid_int():
			port = int(env_port)
		using_config = true
		return
	# 2nd choice: config.cfg (git-ignored). Otherwise: localhost.
	var cfg := ConfigFile.new()
	if cfg.load("res://config.cfg") == OK:
		host = str(cfg.get_value("udp", "host", host))
		port = int(cfg.get_value("udp", "port", port))
		using_config = host != "" and not host.begins_with("<")
	if not using_config:
		host = "localhost"


func _exit_tree() -> void:
	if rec:
		rec.close()


func _mat(c: Color) -> StandardMaterial3D:
	var m := StandardMaterial3D.new()
	m.albedo_color = c
	m.roughness = 0.9
	return m


func _mesh(mesh: Mesh, c: Color, at: Vector3, parent: Node) -> MeshInstance3D:
	var mi := MeshInstance3D.new()
	mi.mesh = mesh
	mi.material_override = _mat(c)
	mi.position = at
	parent.add_child(mi)
	return mi


func _build_world() -> void:
	var env := Environment.new()
	env.background_mode = Environment.BG_SKY
	var sky := Sky.new()
	sky.sky_material = ProceduralSkyMaterial.new()
	env.sky = sky
	env.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
	env.tonemap_mode = Environment.TONE_MAPPER_FILMIC
	var we := WorldEnvironment.new()
	we.environment = env
	add_child(we)

	var sun := DirectionalLight3D.new()
	sun.rotation_degrees = Vector3(-50, -30, 0)
	sun.shadow_enabled = true
	add_child(sun)

	# Ground: a physics body (so a crashed vehicle can land on it) + grass.
	var ground := StaticBody3D.new()
	var gshape := CollisionShape3D.new()
	var box := BoxShape3D.new()
	box.size = Vector3(600, 1, ROAD_LEN + 600)
	gshape.shape = box
	gshape.position = Vector3(0, -0.5, -ROAD_LEN / 2.0)
	ground.add_child(gshape)
	add_child(ground)
	var grass := PlaneMesh.new()
	grass.size = Vector2(600, ROAD_LEN + 600)
	_mesh(grass, Color(0.30, 0.52, 0.25), Vector3(0, 0, -ROAD_LEN / 2.0), self)

	# Road (along -Z, "north"), rough stretch, centre-line dashes.
	var road := PlaneMesh.new()
	road.size = Vector2(ROAD_W, ROAD_LEN)
	_mesh(road, Color(0.22, 0.22, 0.24), Vector3(0, 0.01, -ROAD_LEN / 2.0), self)
	var rough := PlaneMesh.new()
	rough.size = Vector2(ROAD_W, ROUGH_END - ROUGH_START)
	_mesh(rough, Color(0.42, 0.36, 0.28), Vector3(0, 0.015, -(ROUGH_START + ROUGH_END) / 2.0), self)
	var dash := BoxMesh.new()
	dash.size = Vector3(0.15, 0.01, 3.0)
	var d := 5.0
	while d < ROAD_LEN:
		_mesh(dash, Color(0.95, 0.95, 0.9), Vector3(0, 0.02, -d), self)
		d += 10.0

	# Potholes every 40-90 m at a random spot across the road: steer around them, or don't.
	var decor := RandomNumberGenerator.new()          # own seed: decoration never moves the potholes
	decor.seed = 7
	d = 60.0
	while d < ROAD_LEN - 50.0:
		var x := rng.randf_range(-4.5, 4.5)
		potholes.append([d, x])
		_build_pothole(x, d, decor)
		d += rng.randf_range(40.0, 90.0)

	# Speed humps across the full road every 250 m (not on the rough stretch), alternating a
	# striped rubber strip and a reflector-studded cushion, with a warning sign and painted
	# lines on both approaches.
	var warn_line := BoxMesh.new()
	warn_line.size = Vector3(ROAD_W - 1.0, 0.005, 0.3)
	d = 200.0
	var n := 0
	while d < ROAD_LEN - 50.0:
		if d < ROUGH_START or d > ROUGH_END:
			humps.append(d)
			if n % 2 == 0:
				_build_strip(d)
			else:
				_build_cushion(d)
			_build_warning_sign(d - 25.0, 1.0)         # riding away from the start
			_build_warning_sign(d + 25.0, -1.0)        # riding back
			for k in [6.0, 10.0, 14.0]:
				_mesh(warn_line, BUMP_YELLOW, Vector3(0, 0.018, -(d - k)), self)
				_mesh(warn_line, BUMP_YELLOW, Vector3(0, 0.018, -(d + k)), self)
			n += 1
		d += 250.0


const BUMP_YELLOW := Color(0.98, 0.78, 0.05)
const BUMP_BLACK := Color(0.06, 0.06, 0.06)


func _build_strip(d: float) -> void:
	# Rounded rubber bar: the top of a half-buried cylinder, in black/yellow segments.
	var seg := CylinderMesh.new()
	seg.top_radius = 0.25
	seg.bottom_radius = 0.25
	seg.height = 0.6
	var x := -ROAD_W / 2.0 + 0.3
	var i := 0
	while x < ROAD_W / 2.0:
		var mi := _mesh(seg, BUMP_YELLOW if i % 2 == 0 else BUMP_BLACK, Vector3(x, -0.13, -d), self)
		mi.rotation_degrees = Vector3(0, 0, 90)      # cylinder axis across the road
		x += 0.6
		i += 1


func _build_cushion(d: float) -> void:
	# Wide rubber mat with rows of yellow reflector blocks on top.
	var mat := BoxMesh.new()
	mat.size = Vector3(ROAD_W, 0.07, 1.4)
	_mesh(mat, BUMP_BLACK, Vector3(0, 0.035, -d), self)
	var refl := BoxMesh.new()
	refl.size = Vector3(0.35, 0.02, 0.12)
	for row in [-0.45, 0.0, 0.45]:
		var x := -ROAD_W / 2.0 + 0.5
		while x < ROAD_W / 2.0:
			_mesh(refl, BUMP_YELLOW, Vector3(x, 0.08, -d + row), self)
			x += 0.9


func _build_pothole(x: float, d: float, decor: RandomNumberGenerator) -> void:
	# Broken grey rim, dark hole, darker centre for depth, loose chunks around the edge.
	var rim := CylinderMesh.new()
	rim.top_radius = 0.62
	rim.bottom_radius = 0.62
	rim.height = 0.01
	_mesh(rim, Color(0.36, 0.35, 0.33), Vector3(x, 0.016, -d), self)
	var hole := CylinderMesh.new()
	hole.top_radius = 0.47
	hole.bottom_radius = 0.47
	hole.height = 0.01
	_mesh(hole, Color(0.09, 0.08, 0.07), Vector3(x, 0.021, -d), self)
	var deep := CylinderMesh.new()
	deep.top_radius = 0.28
	deep.bottom_radius = 0.28
	deep.height = 0.01
	_mesh(deep, Color(0.02, 0.02, 0.02), Vector3(x + 0.05, 0.026, -d - 0.04), self)
	var chunk := BoxMesh.new()
	chunk.size = Vector3(0.12, 0.04, 0.09)
	for i in 5:
		var ang := decor.randf_range(0.0, TAU)
		var r := decor.randf_range(0.55, 0.8)
		var c := _mesh(chunk, Color(0.30, 0.29, 0.28), Vector3(x + cos(ang) * r, 0.03, -d + sin(ang) * r), self)
		c.rotation = Vector3(0, decor.randf_range(0.0, TAU), decor.randf_range(-0.3, 0.3))


func _build_warning_sign(d: float, dir: float) -> void:
	# Yellow diamond on a post at the right-hand roadside for traffic heading dir
	# (1 = away from the start, -1 = back towards it).
	var board := Node3D.new()
	board.position = Vector3(dir * (ROAD_W / 2.0 + 1.0), 0, -d)
	board.rotation_degrees = Vector3(0, 0 if dir > 0 else 180, 0)
	add_child(board)
	# Solid, slippery post, so a tumbling bike bounces off it instead of passing through.
	var body := StaticBody3D.new()
	var slick := PhysicsMaterial.new()
	slick.friction = 0.0
	slick.bounce = 0.1
	body.physics_material_override = slick
	var cs := CollisionShape3D.new()
	var shape := CylinderShape3D.new()
	shape.radius = 0.08
	shape.height = 2.0
	cs.shape = shape
	cs.position = Vector3(0, 1.0, 0)
	body.add_child(cs)
	board.add_child(body)
	signs.append([board.position, board, board.quaternion, false, cs])
	var post := CylinderMesh.new()
	post.top_radius = 0.04
	post.bottom_radius = 0.04
	post.height = 2.0
	_mesh(post, Color(0.6, 0.6, 0.62), Vector3(0, 1.0, 0), board)
	var plate := BoxMesh.new()
	plate.size = Vector3(0.75, 0.75, 0.03)
	var p := _mesh(plate, BUMP_BLACK, Vector3(0, 2.2, 0), board)
	p.rotation_degrees = Vector3(0, 0, 45)
	var face := BoxMesh.new()
	face.size = Vector3(0.65, 0.65, 0.04)
	var f := _mesh(face, BUMP_YELLOW, Vector3(0, 2.2, 0), board)
	f.rotation_degrees = Vector3(0, 0, 45)
	var mark := BoxMesh.new()                         # the bump symbol: a black bar
	mark.size = Vector3(0.4, 0.08, 0.05)
	_mesh(mark, BUMP_BLACK, Vector3(0, 2.15, 0), board)


func _glow(mi: MeshInstance3D, c: Color, energy: float) -> void:
	var m := mi.material_override as StandardMaterial3D
	m.emission_enabled = true
	m.emission = c
	m.emission_energy_multiplier = energy


func _build_trike(v: Node3D, wheel: CylinderMesh) -> void:
	# Philippine-style e-trike: open frame, canopy on four posts, driver up front and a
	# passenger bench behind. Looks only: the crash body and detection are unchanged.
	var teal := Color(0.17, 0.55, 0.53)
	var dark := Color(0.14, 0.15, 0.17)
	var metal := Color(0.58, 0.6, 0.63)
	var cushion := Color(0.55, 0.32, 0.22)

	var deck := BoxMesh.new()                         # floor pan
	deck.size = Vector3(1.15, 0.1, 2.0)
	_mesh(deck, dark, Vector3(0, 0.5, 0.0), v)
	var skirt := BoxMesh.new()                        # low side panels, clear of the rear wheels
	skirt.size = Vector3(0.06, 0.36, 0.9)
	for sx in [-0.6, 0.6]:
		_mesh(skirt, teal, Vector3(sx, 0.72, 0.0), v)
	var fender := BoxMesh.new()
	fender.size = Vector3(0.18, 0.05, 0.75)
	for fx in [-0.6, 0.6]:
		_mesh(fender, teal, Vector3(fx, 0.71, 0.8), v)

	var nose := BoxMesh.new()                         # front cowl with the headlight
	nose.size = Vector3(0.62, 0.7, 0.4)
	_mesh(nose, teal, Vector3(0, 0.9, -0.95), v)
	var lamp := CylinderMesh.new()
	lamp.top_radius = 0.1
	lamp.bottom_radius = 0.1
	lamp.height = 0.05
	var lm := _mesh(lamp, Color(1.0, 0.95, 0.8), Vector3(0, 1.02, -1.16), v)
	lm.rotation_degrees = Vector3(90, 0, 0)
	_glow(lm, Color(1.0, 0.9, 0.65), 1.5)
	var tail := BoxMesh.new()
	tail.size = Vector3(0.14, 0.07, 0.03)
	for tx in [-0.45, 0.45]:
		_glow(_mesh(tail, Color(0.8, 0.1, 0.1), Vector3(tx, 0.62, 1.02), v), Color(0.9, 0.1, 0.1), 1.0)

	var fork := BoxMesh.new()
	fork.size = Vector3(0.07, 0.75, 0.07)
	_mesh(fork, metal, Vector3(0, 0.62, -1.0), v)
	var bar := BoxMesh.new()
	bar.size = Vector3(0.7, 0.05, 0.05)
	_mesh(bar, dark, Vector3(0, 1.3, -0.8), v)

	var seat := BoxMesh.new()                         # driver: same rider colours as the motorcycle
	seat.size = Vector3(0.45, 0.12, 0.4)
	_mesh(seat, dark, Vector3(0, 0.72, -0.35), v)
	var torso := CapsuleMesh.new()
	torso.radius = 0.22
	torso.height = 0.85
	_mesh(torso, Color(0.15, 0.25, 0.6), Vector3(0, 1.18, -0.38), v)
	var legs := BoxMesh.new()
	legs.size = Vector3(0.36, 0.16, 0.45)
	_mesh(legs, Color(0.12, 0.12, 0.15), Vector3(0, 0.84, -0.6), v)
	var helmet := SphereMesh.new()
	helmet.radius = 0.17
	helmet.height = 0.34
	_mesh(helmet, Color(0.95, 0.95, 0.95), Vector3(0, 1.72, -0.42), v)

	var bench := BoxMesh.new()                        # passenger bench and backrest
	bench.size = Vector3(1.05, 0.14, 0.55)
	_mesh(bench, cushion, Vector3(0, 0.86, 0.45), v)
	var back := BoxMesh.new()
	back.size = Vector3(1.05, 0.5, 0.1)
	_mesh(back, cushion, Vector3(0, 1.15, 0.78), v)

	var post := CylinderMesh.new()                    # canopy on four slim posts
	post.top_radius = 0.03
	post.bottom_radius = 0.03
	post.height = 1.45
	for pz in [-0.75, 0.85]:
		for px in [-0.58, 0.58]:
			_mesh(post, metal, Vector3(px, 1.25, pz), v)
	var roof := BoxMesh.new()
	roof.size = Vector3(1.35, 0.07, 2.05)
	_mesh(roof, Color(0.23, 0.43, 0.31), Vector3(0, 1.98, 0.05), v)

	var hub := CylinderMesh.new()
	hub.top_radius = 0.13
	hub.bottom_radius = 0.13
	hub.height = 0.14
	for p in [Vector3(0, 0.33, -1.0), Vector3(-0.6, 0.33, 0.8), Vector3(0.6, 0.33, 0.8)]:
		var w := _mesh(wheel, Color(0.06, 0.06, 0.07), p, v)
		w.rotation_degrees = Vector3(0, 0, 90)
		var h := _mesh(hub, metal, p, v)
		h.rotation_degrees = Vector3(0, 0, 90)


func _make_vehicle_visual(is_trike: bool) -> Node3D:
	var v := Node3D.new()
	var wheel := CylinderMesh.new()
	wheel.top_radius = 0.33
	wheel.bottom_radius = 0.33
	wheel.height = 0.12
	if is_trike:
		_build_trike(v, wheel)
	else:
		_build_motorcycle(v, wheel)
	return v


func _limb(v: Node3D, a: Vector3, b: Vector3, r: float, c: Color) -> void:
	# A capsule from point a to point b (arms, legs, forks).
	var cap := CapsuleMesh.new()
	cap.radius = r
	cap.height = a.distance_to(b) + 2.0 * r
	var mi := _mesh(cap, c, (a + b) / 2.0, v)
	mi.basis = Basis(Quaternion(Vector3.UP, (b - a).normalized()))


func _build_motorcycle(v: Node3D, wheel: CylinderMesh) -> void:
	# Commuter motorbike with a rider in riding pose. Looks only: wheel positions, the
	# crash body and everything sent to QNX are unchanged. Forward is -Z.
	var red := Color(0.78, 0.13, 0.13)
	var dark := Color(0.13, 0.13, 0.15)
	var metal := Color(0.62, 0.64, 0.67)
	var jacket := Color(0.15, 0.25, 0.6)
	var trousers := Color(0.12, 0.12, 0.15)

	var hub := CylinderMesh.new()                     # wheels: tyre, silver rim, hub
	hub.top_radius = 0.22
	hub.bottom_radius = 0.22
	hub.height = 0.13
	var cap := CylinderMesh.new()
	cap.top_radius = 0.07
	cap.bottom_radius = 0.07
	cap.height = 0.15
	for z in [-0.65, 0.65]:
		var p := Vector3(0, 0.33, z)
		for part in [[wheel, Color(0.06, 0.06, 0.07)], [hub, metal], [cap, dark]]:
			var w := _mesh(part[0], part[1], p, v)
			w.rotation_degrees = Vector3(0, 0, 90)

	var engine := BoxMesh.new()
	engine.size = Vector3(0.3, 0.32, 0.42)
	_mesh(engine, Color(0.3, 0.31, 0.33), Vector3(0, 0.56, -0.02), v)
	_limb(v, Vector3(0.17, 0.42, -0.05), Vector3(0.19, 0.5, 0.78), 0.045, metal)   # exhaust
	_limb(v, Vector3(0, 0.62, -0.25), Vector3(0, 0.72, 0.5), 0.05, dark)          # frame spine

	var tank := SphereMesh.new()                      # rounded fuel tank
	tank.radius = 0.2
	tank.height = 0.34
	var tk := _mesh(tank, red, Vector3(0, 0.93, -0.22), v)
	tk.scale = Vector3(1.0, 0.9, 1.5)
	var cover := BoxMesh.new()                        # side covers under the seat
	cover.size = Vector3(0.3, 0.24, 0.42)
	_mesh(cover, red, Vector3(0, 0.78, 0.3), v)
	var seat := BoxMesh.new()
	seat.size = Vector3(0.3, 0.1, 0.62)
	_mesh(seat, dark, Vector3(0, 0.95, 0.3), v)

	var fender := BoxMesh.new()
	fender.size = Vector3(0.16, 0.04, 0.45)
	_mesh(fender, red, Vector3(0, 0.72, -0.65), v)
	var rf := _mesh(fender, red, Vector3(0, 0.74, 0.62), v)
	rf.rotation_degrees = Vector3(-12, 0, 0)

	for fx in [-0.09, 0.09]:                          # forks, raked back to the bars
		_limb(v, Vector3(fx, 0.33, -0.65), Vector3(fx, 1.12, -0.46), 0.03, metal)
	_limb(v, Vector3(-0.32, 1.17, -0.45), Vector3(0.32, 1.17, -0.45), 0.025, dark)  # handlebar
	var lamp := SphereMesh.new()
	lamp.radius = 0.08
	lamp.height = 0.16
	_glow(_mesh(lamp, Color(1.0, 0.95, 0.8), Vector3(0, 1.02, -0.6), v), Color(1.0, 0.9, 0.65), 1.5)
	var tail := BoxMesh.new()
	tail.size = Vector3(0.12, 0.06, 0.03)
	_glow(_mesh(tail, Color(0.8, 0.1, 0.1), Vector3(0, 0.88, 0.87), v), Color(0.9, 0.1, 0.1), 1.0)

	# Rider: leaning forward, hands on the bars, feet on the pegs.
	var torso := CapsuleMesh.new()
	torso.radius = 0.2
	torso.height = 0.8
	var t := _mesh(torso, jacket, Vector3(0, 1.36, 0.2), v)
	t.rotation_degrees = Vector3(-18, 0, 0)
	for sx in [-1.0, 1.0]:
		var shoulder := Vector3(0.2 * sx, 1.6, 0.08)
		var hand := Vector3(0.3 * sx, 1.18, -0.45)
		_limb(v, shoulder, hand, 0.06, jacket)
		_limb(v, Vector3(0.14 * sx, 1.02, 0.3), Vector3(0.19 * sx, 0.9, -0.08), 0.08, trousers)   # thigh
		_limb(v, Vector3(0.19 * sx, 0.9, -0.08), Vector3(0.2 * sx, 0.5, 0.04), 0.07, trousers)   # shin
	var helmet := SphereMesh.new()
	helmet.radius = 0.17
	helmet.height = 0.34
	_mesh(helmet, Color(0.95, 0.95, 0.95), Vector3(0, 1.9, 0.0), v)
	var visor := BoxMesh.new()
	visor.size = Vector3(0.22, 0.09, 0.05)
	_mesh(visor, Color(0.08, 0.22, 0.26), Vector3(0, 1.92, -0.16), v)


func _get_back_up() -> void:
	# The rider picks the bike up and rides on: standing, on the road, 5 m back along the
	# direction of travel from where it ended up. GPS carries on from here.
	var here := _vehicle_pos()
	var heading := 0.0 if cos(yaw) >= 0.0 else PI          # snap to the road's direction
	var back := Vector3(sin(heading), 0, cos(heading)) * 5.0
	var keep_lat := lat
	var keep_lon := lon
	_spawn_vehicle()
	yaw = heading
	pos = Vector3(clampf(here.x, -ROAD_W / 2.0 + 1.5, ROAD_W / 2.0 - 1.5), 0, here.z) + back
	last_vehicle_pos = pos
	lat = keep_lat
	lon = keep_lon
	bike.position = pos
	bike.rotation = Vector3(0, yaw, 0)


func _spawn_vehicle() -> void:
	if rb:
		rb.queue_free()
		rb = null
		bike = null
	elif bike:
		bike.queue_free()
	if barrier:
		barrier.queue_free()
		barrier = null
	bike = _make_vehicle_visual(trike)
	add_child(bike)
	pos = Vector3(0, 0, -5)
	yaw = 0.0
	speed = 0.0
	prev_speed = 0.0
	lean = 0.0
	steer = 0.0
	lat = START_LAT
	lon = START_LON
	last_vehicle_pos = pos
	mode = Mode.RIDE
	bumps.clear()
	for s in signs:                    # stand knocked-over signs back up, solid again
		s[1].quaternion = s[2]
		s[3] = false
		s[4].disabled = false
	tag = TAG_NORMAL
	tag_until_tick = 0
	bike.position = pos
	if cam == null:
		cam = Camera3D.new()
		cam.fov = 65
		add_child(cam)
	cam_ready = false


func _build_hud() -> void:
	var layer := CanvasLayer.new()
	add_child(layer)
	hud = Label.new()
	hud.position = Vector2(16, 12)
	hud.add_theme_font_size_override("font_size", 18)
	hud.add_theme_color_override("font_color", Color.WHITE)
	hud.add_theme_color_override("font_outline_color", Color.BLACK)
	hud.add_theme_constant_override("outline_size", 6)
	layer.add_child(hud)


func _unhandled_input(event: InputEvent) -> void:
	var k := event as InputEventKey
	if k == null or not k.pressed or k.echo:
		return
	match k.keycode:
		KEY_C:
			_start_crash()
		KEY_X:
			# E-trike: upright stop (a three-wheeler doesn't tip). Motorcycle: hits the
			# barrier and falls, like a real two-wheeler.
			if trike:
				_start_collision()
			else:
				_start_barrier_fall()
		KEY_T:
			trike = not trike
			_spawn_vehicle()
		KEY_B:
			blind = not blind
		KEY_R:
			_get_back_up()
		KEY_HOME:
			_spawn_vehicle()
		KEY_F2:
			_toggle_recording()


func _set_tag(t: int, ticks: int) -> void:
	tag = t
	tag_until_tick = tick + ticks


func _physics_process(delta: float) -> void:
	tick += 1
	var imu: Array = []
	match mode:
		Mode.RIDE:
			imu = _step_ride(delta)
		Mode.COLLISION:
			imu = _step_collision(delta)
		Mode.CRASH:
			imu = _step_crash(delta)
	if mode == Mode.RIDE and tick >= tag_until_tick:
		tag = TAG_NORMAL
	_send(imu)
	if mode == Mode.RIDE:
		_check_signs()


func _check_signs() -> void:
	# Riding into a sign post: knock it over, and crash (or just stop if barely moving).
	var fwd := Vector3(-sin(yaw), 0, -cos(yaw))
	var nose := pos + fwd * (WHEELBASE / 2.0 + 0.2)
	var reach := 0.7 if trike else 0.4
	for s in signs:
		var post: Vector3 = s[0]
		if s[3] or Vector2(nose.x - post.x, nose.z - post.z).length() > reach:
			continue
		if speed < 2.0:
			speed = 0.0                    # bumped it gently: stop against the post
			return
		s[3] = true
		var axis := Vector3.UP.cross(fwd).normalized()   # tip over in the direction of travel
		var down: Quaternion = Quaternion(axis, deg_to_rad(80.0)) * s[1].quaternion
		create_tween().tween_property(s[1], "quaternion", down, 0.35)
		# The post stays solid for the impact, then goes soft so the falling sign
		# doesn't shove the bike around.
		var cs: CollisionShape3D = s[4]
		get_tree().create_timer(0.2).timeout.connect(func(): cs.disabled = true)
		if trike:
			# Stop on screen at the post's face; the reported speed (what QNX sees) is unchanged.
			_start_collision(false, maxf(0.0, (post - pos).dot(fwd) - TRIKE_FRONT - 0.08))
		else:
			_start_crash()
		return


func _add_bump(amp_g: float, dur_s: float, pitch_dps: float, look := 1.0) -> void:
	# look: how the body moves on screen (1 = up over a hump, -1 = down into a hole).
	bumps.append([tick, maxi(3, int(dur_s * 100.0)), amp_g, pitch_dps, look])


func _check_features(old_d: float, new_d: float) -> void:
	# Front wheel, then rear wheel, crossing each pothole / hump exactly once, in either
	# riding direction. cos(yaw) > 0 = heading away from the start.
	var heading := cos(yaw)
	for wi in 2:
		var off: float = (WHEELBASE / 2.0 if wi == 0 else -WHEELBASE / 2.0) * heading
		var lo := minf(old_d, new_d) + off
		var hi := maxf(old_d, new_d) + off
		for ph in potholes:
			if lo < ph[0] and ph[0] <= hi and absf(pos.x - float(ph[1])) < 0.6:
				_add_bump(clampf(1.0 + 0.3 * speed, 1.5, 7.0), 0.5 / maxf(speed, 1.0), 70.0, -1.0)
				speed = maxf(speed - 0.3, 0.0)
				_set_tag(TAG_POTHOLE, 150)
		for hd in humps:
			if lo < hd and hd <= hi:
				_add_bump(clampf(0.07 * speed * speed, 0.4, 7.0),
						clampf(0.6 / maxf(speed, 1.0), 0.06, 0.25), 30.0)
				_set_tag(TAG_SPEED_HUMP, 150)


func _step_ride(dt: float) -> Array:
	var throttle := Input.is_key_pressed(KEY_W) or Input.is_key_pressed(KEY_UP)
	var braking := Input.is_key_pressed(KEY_S) or Input.is_key_pressed(KEY_DOWN)
	var right := Input.is_key_pressed(KEY_D) or Input.is_key_pressed(KEY_RIGHT)
	var left := Input.is_key_pressed(KEY_A) or Input.is_key_pressed(KEY_LEFT)

	prev_speed = speed
	if braking:
		speed -= BRAKE * dt
	elif throttle:
		speed += ACCEL * dt
	else:
		speed -= 0.4 * dt              # rolling resistance
	speed = clampf(speed, 0.0, MAX_SPEED)
	var decel_g := (prev_speed - speed) / dt / G
	if braking and decel_g > 0.6:
		_set_tag(TAG_HARD_BRAKE, 100)

	var input_dir := (1.0 if right else 0.0) - (1.0 if left else 0.0)
	var yaw_rate := 0.0                # rad/s, positive = turning left
	var ay := 0.0
	var gx := 0.0
	var az := 1.0
	if trike:
		# No leaning: a steered three-wheeler feels the turn as sideways acceleration.
		steer = lerpf(steer, input_dir * TRIKE_MAX_STEER, minf(1.0, 4.0 * dt))
		yaw_rate = -speed * tan(steer) / WHEELBASE
		ay = speed * yaw_rate / G
		lean = 0.0
	else:
		# Leaning bike: coordinated turn, load stays along the bike's own up axis.
		var old_lean := lean
		var target := input_dir * MAX_LEAN if speed > 2.0 else 0.0
		lean = lerpf(lean, target, minf(1.0, 3.0 * dt))
		if speed > 0.5:
			yaw_rate = -G * tan(deg_to_rad(lean)) / maxf(speed, 1.0)
		gx = (lean - old_lean) / dt
		az = 1.0 / cos(deg_to_rad(lean))
	yaw += yaw_rate * dt

	var fwd := Vector3(-sin(yaw), 0, -cos(yaw))
	var old_d := -pos.z
	pos += fwd * speed * dt
	pos.x = clampf(pos.x, -ROAD_W / 2.0 - 20.0, ROAD_W / 2.0 + 20.0)
	var new_d := -pos.z
	_check_features(old_d, new_d)

	# Active bumps: a half-sine jolt up, then a smaller rebound.
	var bump_az := 0.0
	var bump_gy := 0.0
	var look_az := 0.0                 # on-screen body motion; dips for potholes
	var keep: Array = []
	for bm in bumps:
		var k: int = tick - int(bm[0])
		var n: int = bm[1]
		if k < n:
			var s := sin(PI * (k + 0.5) / n)
			bump_az += float(bm[2]) * s
			bump_gy += float(bm[3]) * s
			look_az += float(bm[2]) * s * float(bm[4])
			keep.append(bm)
		elif k < 2 * n:
			var s2 := sin(PI * (k - n + 0.5) / n)
			bump_az -= 0.4 * float(bm[2]) * s2
			bump_gy -= 0.5 * float(bm[3]) * s2
			look_az -= 0.4 * float(bm[2]) * s2 * float(bm[4])   # a hole's far edge kicks up
			keep.append(bm)
	bumps = keep
	var shake_from := bump_az

	# Rough stretch: constant shaking plus frequent sharp jolts.
	if new_d >= ROUGH_START and new_d <= ROUGH_END and speed > 0.5:
		bump_az += randfn(0.0, 0.3)
		if rng.randf() < 0.02:
			_add_bump(rng.randf_range(1.0, 4.5), 0.04, 50.0)
		_set_tag(TAG_ROUGH_ROAD, 50)
	if speed > 0.5:
		bump_az += randfn(0.0, 0.02 + 0.004 * speed)   # ordinary road vibration

	# Visual only: bounce and pitch with the jolt (the IMU values below are unchanged).
	var bounce := clampf((look_az + bump_az - shake_from) * 0.04, -0.10, 0.15)
	var pitch := clampf(bump_gy * 0.12, -8.0, 8.0)
	bike.position = pos + Vector3(0, bounce, 0)
	bike.rotation = Vector3(deg_to_rad(pitch), yaw, -deg_to_rad(lean))

	var ax := (speed - prev_speed) / dt / G
	return [ax, ay, az + bump_az, gx, bump_gy - 15.0 * maxf(decel_g, 0.0), rad_to_deg(yaw_rate), speed, lean]


func _start_crash() -> void:
	if mode != Mode.RIDE or speed < 2.0:
		return
	var fwd := Vector3(-sin(yaw), 0, -cos(yaw))
	var right := Vector3(cos(yaw), 0, -sin(yaw))
	rb = RigidBody3D.new()
	rb.mass = 220.0
	rb.center_of_mass_mode = RigidBody3D.CENTER_OF_MASS_MODE_CUSTOM
	rb.center_of_mass = Vector3(0, 0.6, 0)
	var pm := PhysicsMaterial.new()
	pm.friction = 0.7
	pm.bounce = 0.15
	rb.physics_material_override = pm
	var cs := CollisionShape3D.new()
	var shape := BoxShape3D.new()
	shape.size = Vector3(1.4, 1.6, 2.2) if trike else Vector3(0.5, 1.2, 1.8)
	cs.shape = shape
	cs.position = Vector3(0, shape.size.y / 2.0 + 0.02, 0)
	rb.add_child(cs)
	add_child(rb)
	rb.global_transform = bike.global_transform
	bike.reparent(rb, true)

	# Impact: lose 40% of the speed in one tick, get thrown sideways and rolled over.
	var side := right * (1.0 if rng.randf() < 0.5 else -1.0)
	prev_vel = fwd * speed             # velocity just before impact -> first IMU sample spikes
	rb.linear_velocity = fwd * speed * 0.6 + side * rng.randf_range(1.5, 3.0) + Vector3.UP
	rb.angular_velocity = fwd * rng.randf_range(4.0, 7.0) * (1.0 if side.dot(right) > 0.0 else -1.0) \
			+ Vector3.UP * rng.randf_range(-2.0, 2.0)
	mode = Mode.CRASH
	_set_tag(TAG_CRASH, 1000000)


func _step_crash(dt: float) -> Array:
	# What a body-mounted IMU would measure on the tumbling rigid body.
	var vel := rb.linear_velocity
	var acc := (vel - prev_vel) / dt
	prev_vel = vel
	var specific := acc + Vector3(0, G, 0)          # accelerometers feel gravity as +1 g up
	var inv := rb.global_transform.basis.inverse()
	var a_local: Vector3 = (inv * specific) / G
	var w_local: Vector3 = inv * rb.angular_velocity
	var up := rb.global_transform.basis.y.normalized()
	var lean_deg := rad_to_deg(acos(clampf(up.dot(Vector3.UP), -1.0, 1.0)))
	var spd := Vector2(vel.x, vel.z).length()
	# Godot body axes: forward = -Z, left = -X, up = +Y  ->  RiderCore X fwd, Y left, Z up.
	return [-a_local.z, -a_local.x, a_local.y,
			rad_to_deg(-w_local.z), rad_to_deg(-w_local.x), rad_to_deg(w_local.y),
			spd, lean_deg]


func _start_collision(spawn_barrier := true, stop_at := INF) -> void:
	# stop_at: how far the vehicle may still move on screen before it touches the
	# obstacle. Only the picture stops there; the speed profile sent to QNX is the same.
	if mode != Mode.RIDE or speed < 2.0:
		return
	mode = Mode.COLLISION
	collision_t = 0
	collision_v0 = speed
	collision_ticks = rng.randi_range(8, 25)
	collision_travel = 0.0
	collision_stop = stop_at
	_set_tag(TAG_FRONTAL, 1000000)
	if spawn_barrier:                  # not when something real was hit (a sign post)
		_spawn_barrier(TRIKE_BARRIER_AT)
		collision_stop = TRIKE_BARRIER_AT - 0.3 - TRIKE_FRONT


func _start_barrier_fall() -> void:
	# Motorcycle into a wall: the barrier is solid, so the tumbling bike slams into it.
	if mode != Mode.RIDE or speed < 2.0:
		return
	_spawn_barrier()
	_start_crash()


func _spawn_barrier(ahead := 1.4) -> void:
	# Orange block ahead of the vehicle. A StaticBody3D, so a crashing bike hits it
	# instead of passing through; the upright e-trike stops at its face.
	var fwd := Vector3(-sin(yaw), 0, -cos(yaw))
	var body := StaticBody3D.new()
	var slick := PhysicsMaterial.new()           # no friction: a bike that hits it can still
	slick.friction = 0.0                          # roll over instead of being pinned upright
	slick.bounce = 0.1
	body.physics_material_override = slick
	barrier = body
	add_child(body)
	var bm := BoxMesh.new()
	bm.size = Vector3(2.5, 1.2, 0.6)
	_mesh(bm, Color(1.0, 0.45, 0.05), Vector3.ZERO, body)
	var cs := CollisionShape3D.new()
	var shape := BoxShape3D.new()
	shape.size = bm.size
	cs.shape = shape
	body.add_child(cs)
	body.position = pos + fwd * ahead + Vector3(0, 0.6, 0)
	body.rotation.y = yaw


func _step_collision(dt: float) -> Array:
	prev_speed = speed
	collision_t += 1
	speed = maxf(0.0, collision_v0 * (1.0 - float(collision_t) / float(collision_ticks)))
	var fwd := Vector3(-sin(yaw), 0, -cos(yaw))
	var step := minf(speed * dt, maxf(0.0, collision_stop - collision_travel))
	collision_travel += step
	pos += fwd * step                                   # on screen: never into the obstacle
	var ax := (speed - prev_speed) / dt / G
	var jolt := 0.0
	var gy := 0.0
	if collision_t <= collision_ticks:
		var s := sin(PI * (collision_t - 0.5) / collision_ticks)
		jolt = 0.3 * absf(ax) * s
		gy = -150.0 * s                             # nose pitches into the obstacle
	lean = lerpf(lean, 0.0, minf(1.0, 5.0 * dt))
	bike.position = pos
	bike.rotation = Vector3(0, yaw, -deg_to_rad(lean))
	return [ax, 0.0, cos(deg_to_rad(lean)) + jolt, 0.0, gy, 0.0, speed, lean]


func _vehicle_pos() -> Vector3:
	if mode == Mode.CRASH and rb:
		return rb.global_position
	return pos


func _send(raw: Array) -> void:
	if raw.size() != 8:
		return
	var v: Array = []
	for i in 3:
		v.append(clampf(float(raw[i]) + randfn(0.0, 0.02), -IMU_RANGE_G, IMU_RANGE_G))
	for i in range(3, 6):
		v.append(clampf(float(raw[i]) + randfn(0.0, 0.5), -GYRO_RANGE_DPS, GYRO_RANGE_DPS))
	v.append(maxf(float(raw[6]), 0.0))
	v.append(float(raw[7]) + randfn(0.0, 0.3))
	last_speed = v[6]
	last_lean = v[7]

	# Fake GPS: start at the landmark, move with the vehicle (-Z north, +X east).
	var p := _vehicle_pos()
	lat += -(p.z - last_vehicle_pos.z) / 111320.0
	lon += (p.x - last_vehicle_pos.x) / (111320.0 * cos(deg_to_rad(lat)))
	last_vehicle_pos = p
	var lat_e7 := int(round(lat * 1e7))
	var lon_e7 := int(round(lon * 1e7))

	var buf := StreamPeerBuffer.new()
	buf.big_endian = false
	buf.put_u32(MAGIC)
	buf.put_u16(PROTO_VER)
	buf.put_u16(0 if blind else tag)
	buf.put_u32(seq & 0xFFFFFFFF)
	buf.put_u32(0)
	buf.put_u64(tick * 10000)                       # sim time in microseconds (100 Hz)
	for f in v:
		buf.put_float(f)
	buf.put_32(lat_e7)
	buf.put_32(lon_e7)
	var pkt := buf.data_array
	if pkt.size() == 64:
		udp.put_packet(pkt)
		sent += 1

	if rec:                                         # same columns as tools/scenario_gen.py
		rec.store_line("%d,%d,%d,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%d,%d" % [
				seq, tick * 10000, tag, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], lat_e7, lon_e7])
	seq += 1


func _toggle_recording() -> void:
	if rec:
		rec.close()
		rec = null
		print("RiderCore sim: recording saved to ", ProjectSettings.globalize_path(rec_path))
		return
	DirAccess.make_dir_recursive_absolute(ProjectSettings.globalize_path("res://recordings"))
	var stamp := Time.get_datetime_string_from_system().replace(":", "-")
	rec_path = "res://recordings/ride_%s.csv" % stamp
	rec = FileAccess.open(rec_path, FileAccess.WRITE)
	if rec:
		rec.store_line("seq,ts_us,flags,ax,ay,az,gx,gy,gz,speed_mps,lean_deg,lat_e7,lon_e7")


func _process(_delta: float) -> void:
	var target := _vehicle_pos()
	var back := Vector3(sin(yaw), 0, cos(yaw))
	var want := target + back * 7.0 + Vector3(0, 3.0, 0)
	if cam_ready:
		cam.position = cam.position.lerp(want, 0.15)
	else:
		cam.position = want
		cam_ready = true
	cam.look_at(target + Vector3(0, 1.0, 0), Vector3.UP)
	_update_hud()


func _update_hud() -> void:
	var dest := "QNX target" if using_config \
			else "localhost - set RIDERCORE_HOST to reach QNX"
	var vname := "e-trike" if trike else "motorcycle"
	var mode_s: String = ["RIDING", "CRASHED (Godot physics)", "FRONTAL COLLISION"][mode]
	var event_s: String = TAG_NAMES.get(tag, "?")
	var flags := ""
	if blind:
		flags += "   BLIND"
	if rec:
		flags += "   REC"
	var hint := "\n>> Press R to get back on the %s" % ("e-trike" if trike else "bike") if mode != Mode.RIDE else ""
	hud.text = "RiderCore sim  |  %s  |  %s\n" % [vname, mode_s] \
			+ "speed %5.1f km/h   lean %5.1f deg   event: %s\n" % [last_speed * 3.6, last_lean, event_s] \
			+ "sending 100 Hz to %s   packets %d%s\n\n" % [dest, sent, flags] \
			+ "W/S throttle/brake   A/D steer   C crash   X frontal collision\n" \
			+ "T motorcycle/e-trike   B blind   F2 record   R get back up   Home restart" + hint

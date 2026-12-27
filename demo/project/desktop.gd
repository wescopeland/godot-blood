extends Node

func _ready() -> void:
	var rover: Rover = $World/Rover
	await get_tree().process_frame
	await get_tree().process_frame
	var ok := rover.speed == 6.0 and rover.readied == 1 and rover.frames > 0 \
		and BloodProbe.new().greet("wörld") == "hello wörld"
	print("DESKTOP ", "PASS" if ok else "FAIL")
	get_tree().quit(0 if ok else 1)

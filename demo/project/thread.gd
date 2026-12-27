extends SceneTree

var shared := BloodProbe.new()
var rejected := false

func work() -> int:
	var total := 0
	for i in 1000:
		total += BloodProbe.new().add(i, 1)
	print("thread greeting: ", BloodProbe.new().greet("thread"))
	var result := shared.add(2, 3)
	print("main thread object used from another thread returned ", result)
	rejected = result == 0
	return total

func _init() -> void:
	var thread := Thread.new()
	thread.start(work)
	var total: int = thread.wait_to_finish()
	var result := shared.add(2, 3)
	print("main thread object used from main thread returned ", result)
	var ok := total == 500500 and rejected and result == 5
	print("THREAD ", "PASS" if ok else "FAIL")
	quit(0 if ok else 1)

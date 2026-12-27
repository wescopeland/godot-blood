#include "interface.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

enum {
	EVENT_REGISTER = 0,
	EVENT_CREATE = 1,
	EVENT_FREE = 2,
	EVENT_CALL = 3,
	EVENT_STARTUP = 4,
	MEMBER_METHOD = 0,
	MEMBER_STATIC = 1,
	MEMBER_VIRTUAL = 2,
	MEMBER_GETTER = 3,
	MEMBER_SETTER = 4,
	MEMBER_READ_ONLY = 5,
	MEMBER_NOTIFICATION = 6,
	MEMBER_TO_STRING = 7,
	NO_INDEX = 0xffffff,
	MAX_ARGS = 10,
	SLOT_WORDS = 8,
	UTILITY_SLOTS = 114,
	NOTIFICATION_POSTINITIALIZE = 0,
	PROPERTY_USAGE_DEFAULT = 6,
	PROPERTY_USAGE_NIL_IS_VARIANT = 1 << 17,
	TYPE_NIL = GDEXTENSION_VARIANT_TYPE_NIL,
	TYPE_OBJECT = GDEXTENSION_VARIANT_TYPE_OBJECT,
	TYPE_VARIANT = GDEXTENSION_VARIANT_TYPE_VARIANT_MAX,
	TYPE_VOID = TYPE_VARIANT + 1,
	TYPE_COUNT = TYPE_VOID + 1,
};

static const GDExtensionInt HASH_OBJECT_NOTIFICATION = 4023243586;
static const GDExtensionInt HASH_OBJECT_EMIT_SIGNAL = 4047867050;
static const GDExtensionInt HASH_REF_COUNTED_COUNT = 2240911060;
static const GDExtensionInt HASH_ENGINE_IS_EDITOR_HINT = 36873697;
static const GDExtensionInt HASH_PACKED_RESIZE = 848867239;

static const uint8_t type_sizes[TYPE_COUNT] = {
	0, 1, 8, 8, 8, 8, 8, 16, 16, 12, 12, 24, 16, 16, 16, 16, 24, 36, 48, 64,
	16, 8, 8, 8, 8, 16, 16, 8, 8, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 24, 0,
};

typedef uint64_t StringName;
typedef uint64_t String;

typedef struct {
	uint64_t instance;
	uint64_t args;
	uint64_t ret;
	uint64_t rejected;
} Event;

typedef struct Method {
	StringName name;
	uint32_t class_index;
	uint32_t depth;
	uint32_t index;
	uint32_t hash;
	uint32_t argument_count;
	uint32_t default_count;
	uint32_t types[MAX_ARGS];
	uint32_t return_type;
	uint8_t return_is_ref;
	uint64_t *defaults;
	struct Method *next;
} Method;

typedef struct Class {
	StringName name;
	StringName parent;
	StringName engine_class;
	uint32_t index;
	uint32_t depth;
	struct Class *super;
	Method *methods;
	Method *virtuals;
	Method *notification;
	Method *to_string;
	struct Class *next;
} Class;

typedef struct {
	Class *class;
	GDExtensionObjectPtr object;
	uint32_t active_calls;
	uint8_t pending_free;
	uint64_t boxes[];
} Instance;

typedef struct Frame {
	Instance *instance;
	uint32_t depth;
	struct Frame *previous;
} Frame;

extern uint8_t godot_blood_init(uint64_t get_proc_address, uint64_t library, uint64_t initialization);
extern const char *blood_last_trap_msg(void);

static GDExtensionClassLibraryPtr library;
static Class *classes;
static int registered;
static StringName *argument_names;
static uint32_t *argument_types;
static size_t argument_count;
static uint64_t *default_variants;
static size_t default_count;
static uint8_t has_property_hint;
static uint32_t property_hint_value;
static String property_hint_string;
static StringName property_class_name;
static uint32_t property_usage_value;
static _Thread_local Frame *frame;
static GDExtensionVariantFromTypeConstructorFunc variant_from_type[GDEXTENSION_VARIANT_TYPE_VARIANT_MAX];
static GDExtensionTypeFromVariantConstructorFunc type_from_variant[GDEXTENSION_VARIANT_TYPE_VARIANT_MAX];
static GDExtensionPtrConstructor default_constructors[GDEXTENSION_VARIANT_TYPE_VARIANT_MAX];
static GDExtensionPtrConstructor copy_constructors[GDEXTENSION_VARIANT_TYPE_VARIANT_MAX];
static GDExtensionPtrDestructor destructors[TYPE_COUNT];
static _Atomic GDExtensionPtrUtilityFunction utilities[UTILITY_SLOTS];
static GDExtensionMethodBindPtr object_notification;
static GDExtensionMethodBindPtr object_emit_signal;
static GDExtensionMethodBindPtr ref_counted_init_ref;
static GDExtensionMethodBindPtr ref_counted_unreference;
static void *ref_counted_tag;
static _Atomic int64_t live_instances;

static GDExtensionPtrBuiltInMethod packed_resize[GDEXTENSION_VARIANT_TYPE_VARIANT_MAX];

void gb_destroy(uint32_t type, void *value);
void gb_classes_shutdown(void);
static void instance_free(Instance *instance, uint32_t depth);

static StringName string_name(const char *text, size_t length) {
	StringName name = 0;
	gb_string_name_new_with_utf8_chars_and_len(&name, text, (GDExtensionInt)length);
	return name;
}

static void name_free(StringName *name) {
	gb_destroy(GDEXTENSION_VARIANT_TYPE_STRING_NAME, name);
}

void gb_default_value(uint32_t type, void *value) {
	if (default_constructors[type]) default_constructors[type](value, NULL);
}

static void set_default(uint32_t type, void *value) {
	if (type == TYPE_VOID) return;
	if (type == TYPE_NIL || type == TYPE_VARIANT) gb_p_variant_new_nil(value);
	else if (type == TYPE_OBJECT) *(uint64_t *)value = 0;
	else default_constructors[type](value, NULL);
}

void gb_copy(uint32_t type, void *target, const void *source) {
	if (type == TYPE_VARIANT) gb_p_variant_new_copy(target, source);
	else if (destructors[type]) copy_constructors[type](target, &source);
	else memcpy(target, source, type_sizes[type]);
}

void gb_destroy(uint32_t type, void *value) {
	if (type == TYPE_VARIANT) gb_p_variant_destroy(value);
	else if (destructors[type]) destructors[type](value);
}

void gb_variant_from_type(uint32_t type, void *variant, void *value) {
	if (type == TYPE_NIL || type == TYPE_VOID) gb_p_variant_new_nil(variant);
	else if (type == TYPE_VARIANT) gb_p_variant_new_copy(variant, value);
	else variant_from_type[type](variant, value);
}

void gb_type_from_variant(uint32_t type, void *value, const void *variant) {
	if (type == TYPE_NIL) return;
	if (type == TYPE_VARIANT) gb_p_variant_new_copy(value, variant);
	else type_from_variant[type](value, (GDExtensionVariantPtr)variant);
}

uint64_t gb_utility_function(uint32_t slot, const char *name, size_t length, int64_t hash) {
	GDExtensionPtrUtilityFunction fn = atomic_load_explicit(&utilities[slot], memory_order_acquire);
	if (!fn) {
		StringName key = string_name(name, length);
		fn = gb_variant_get_ptr_utility_function(&key, hash);
		gb_destroy(GDEXTENSION_VARIANT_TYPE_STRING_NAME, &key);
		if (fn) atomic_store_explicit(&utilities[slot], fn, memory_order_release);
	}
	return (uint64_t)fn;
}

void gb_utility_call(uint64_t function, uint64_t *ret, const uint64_t *args, const uint32_t *offsets, size_t count) {
	const void *pointers[MAX_ARGS];
	if (count > MAX_ARGS) return;
	for (size_t i = 0; i < count; i++) pointers[i] = args + offsets[i];
	((GDExtensionPtrUtilityFunction)function)(ret, pointers, (int32_t)count);
}

static int dispatch(uint32_t kind, uint32_t class_index, uint32_t member, Instance *instance, uint32_t depth, Event *event) {
	if (kind == EVENT_CALL && instance && instance->pending_free) return 0;
	if (instance) instance->active_calls++;
	Frame next = { instance, depth, frame };
	frame = &next;
	uint8_t finished = godot_blood_init(0, (uint64_t)event, (uint64_t)member << 32 | class_index << 8 | kind);
	frame = next.previous;
	if (!finished) {
		if (kind == EVENT_CALL && instance) {
			instance->boxes[depth] = 0;
			instance->boxes[next.depth] = 0;
		}
		gb_print_error_with_message("Blood code trapped", blood_last_trap_msg(), "", "", 0, 0);
	}
	if (instance) {
		instance->active_calls--;
		if (!instance->active_calls && instance->pending_free) {
			instance_free(instance, instance->class->depth);
			live_instances--;
		}
	}
	return finished && !event->rejected;
}

void gb_event_read(uint64_t handle, Event *event) {
	*event = *(const Event *)handle;
}

void gb_event_set_instance(uint64_t handle, uint64_t instance) {
	((Event *)handle)->instance = instance;
}

void gb_event_reject(uint64_t handle) {
	((Event *)handle)->rejected = 1;
	gb_print_error_with_message("Blood object is not available", "Another method of this object is still running, it trapped earlier, or it belongs to another thread. Wrap calls that can come back to the object in godot.lend.", "", "", 0, 0);
}

uint64_t gb_frame_object(void) {
	return frame && frame->instance ? (uint64_t)frame->instance->object : 0;
}

uint64_t gb_frame_swap(uint64_t box) {
	if (!frame || !frame->instance) return 0;
	uint64_t previous = frame->instance->boxes[frame->depth];
	frame->instance->boxes[frame->depth] = box;
	return previous;
}

uint64_t gb_frame_enter_parent(void) {
	if (!frame || !frame->instance || !frame->depth) return 0;
	return frame->instance->boxes[--frame->depth];
}

void gb_frame_leave_parent(void) {
	frame->depth++;
}

void gb_argument_copy(uint32_t type, uint64_t args, uint64_t index, void *value) {
	gb_copy(type, value, ((const void *const *)args)[index]);
}

uint64_t gb_argument_ref(uint64_t args, uint64_t index) {
	const void *slot = ((const void *const *)args)[index];
	return slot ? (uint64_t)gb_ref_get_object(slot) : 0;
}

static int is_ref_counted(GDExtensionObjectPtr object) {
	return object && gb_object_cast_to(object, ref_counted_tag);
}

void gb_return_move(uint32_t type, uint64_t ret, void *value) {
	gb_destroy(type, (void *)ret);
	memcpy((void *)ret, value, type_sizes[type]);
	if (type != TYPE_OBJECT) return;
	GDExtensionObjectPtr object = *(GDExtensionObjectPtr *)value;
	GDExtensionBool is_alive;
	if (is_ref_counted(object)) gb_object_method_bind_ptrcall(ref_counted_init_ref, object, NULL, &is_alive);
}

void gb_return_ref(uint64_t ret, uint64_t object) {
	gb_ref_set_object((GDExtensionRefPtr)ret, (GDExtensionObjectPtr)object);
}

static void instance_free(Instance *instance, uint32_t depth) {
	Class *class = instance->class;
	while (class && class->depth > depth) class = class->super;
	for (; class; class = class->super) {
		if (!instance->boxes[class->depth]) continue;
		Event event = { .instance = instance->boxes[class->depth] };
		dispatch(EVENT_FREE, class->index, NO_INDEX, NULL, 0, &event);
	}
	free(instance);
}

static GDExtensionObjectPtr class_create(void *userdata, GDExtensionBool notify_postinitialize) {
	Class *class = userdata;
	GDExtensionObjectPtr object = gb_classdb_construct_object3(&class->engine_class);
	Instance *instance = calloc(1, sizeof(Instance) + sizeof(uint64_t) * (class->depth + 1));
	instance->class = class;
	instance->object = object;
	for (uint32_t depth = 0; depth <= class->depth; depth++) {
		Class *level = class;
		while (level->depth > depth) level = level->super;
		Event event = { 0 };
		if (!dispatch(EVENT_CREATE, level->index, NO_INDEX, instance, depth, &event)) {
			if (depth) instance_free(instance, depth - 1);
			else free(instance);
			gb_object_destroy(object);
			return NULL;
		}
		instance->boxes[depth] = event.instance;
	}
	gb_object_set_instance(object, &class->name, instance);
	live_instances++;
	if (notify_postinitialize) {
		int64_t what = NOTIFICATION_POSTINITIALIZE;
		GDExtensionBool reversed = 0;
		const void *args[] = { &what, &reversed };
		gb_object_method_bind_ptrcall(object_notification, object, args, NULL);
	}
	return object;
}

static void class_free(void *userdata, GDExtensionClassInstancePtr data) {
	Instance *instance = data;
	instance->object = NULL;
	if (instance->active_calls) {
		instance->pending_free = 1;
		return;
	}
	instance_free(instance, instance->class->depth);
	live_instances--;
}

static void method_ptrcall(void *userdata, GDExtensionClassInstancePtr data, const GDExtensionConstTypePtr *args, GDExtensionTypePtr ret) {
	Method *method = userdata;
	Instance *instance = data;
	Event event = {
		.instance = instance ? instance->boxes[method->depth] : 0,
		.args = (uint64_t)args,
		.ret = (uint64_t)ret,
	};
	if (dispatch(EVENT_CALL, method->class_index, method->index, instance, method->depth, &event)) return;
	if (!ret) return;
	if (method->return_is_ref) gb_ref_set_object((GDExtensionRefPtr)ret, NULL);
	else {
		gb_destroy(method->return_type, ret);
		set_default(method->return_type, ret);
	}
}

static void dispatch_notification(Instance *instance, Class *class, int64_t what, GDExtensionBool reversed) {
	if (!class) return;
	if (!reversed) dispatch_notification(instance, class->super, what, reversed);
	if (class->notification && !instance->pending_free) {
		const void *args[] = { &what };
		method_ptrcall(class->notification, instance, args, NULL);
	}
	if (reversed) dispatch_notification(instance, class->super, what, reversed);
}

static void class_notification(GDExtensionClassInstancePtr data, int32_t what, GDExtensionBool reversed) {
	Instance *instance = data;
	dispatch_notification(instance, instance->class, (int64_t)what, reversed);
}

static void class_to_string(GDExtensionClassInstancePtr data, GDExtensionBool *r_is_valid, GDExtensionStringPtr p_out) {
	Instance *instance = data;
	for (Class *class = instance->class; class; class = class->super) {
		if (!class->to_string) continue;
		Method *method = class->to_string;
		Event event = {
			.instance = instance->boxes[method->depth],
			.args = 0,
			.ret = (uint64_t)p_out,
		};
		*r_is_valid = dispatch(EVENT_CALL, method->class_index, method->index, instance, method->depth, &event) ? 1 : 0;
		return;
	}
	*r_is_valid = 0;
}

static void virtual_call(GDExtensionClassInstancePtr instance, GDExtensionConstStringNamePtr name, void *userdata, const GDExtensionConstTypePtr *args, GDExtensionTypePtr ret) {
	method_ptrcall(userdata, instance, args, ret);
}

static void *find_virtual(void *userdata, GDExtensionConstStringNamePtr name, uint32_t hash) {
	for (Class *class = userdata; class; class = class->super) {
		for (Method *method = class->virtuals; method; method = method->next) {
			if (method->name == *(const StringName *)name && (!method->hash || method->hash == hash)) return method;
		}
	}
	return NULL;
}

static void method_call(void *userdata, GDExtensionClassInstancePtr instance, const GDExtensionConstVariantPtr *args, GDExtensionInt count, GDExtensionVariantPtr ret, GDExtensionCallError *error) {
	Method *method = userdata;
	uint32_t min_args = method->argument_count - method->default_count;
	if (count < min_args) {
		error->error = GDEXTENSION_CALL_ERROR_TOO_FEW_ARGUMENTS;
		error->expected = (int32_t)min_args;
		return;
	}
	if (count > method->argument_count) {
		error->error = GDEXTENSION_CALL_ERROR_TOO_MANY_ARGUMENTS;
		error->expected = (int32_t)method->argument_count;
		return;
	}
	GDExtensionConstVariantPtr call_args[MAX_ARGS];
	for (uint32_t i = 0; i < (uint32_t)count; i++) call_args[i] = args[i];
	for (uint32_t i = (uint32_t)count; i < method->argument_count; i++) {
		call_args[i] = method->defaults + (i - min_args) * 3;
	}
	for (uint32_t i = 0; i < method->argument_count; i++) {
		if (method->types[i] == TYPE_VARIANT) continue;
		if (!gb_variant_can_convert_strict(gb_variant_get_type(call_args[i]), method->types[i])) {
			error->error = GDEXTENSION_CALL_ERROR_INVALID_ARGUMENT;
			error->argument = (int32_t)i;
			error->expected = (int32_t)method->types[i];
			return;
		}
	}
	uint64_t slots[MAX_ARGS][SLOT_WORDS];
	uint64_t result[SLOT_WORDS];
	const void *pointers[MAX_ARGS];
	for (uint32_t i = 0; i < method->argument_count; i++) {
		gb_type_from_variant(method->types[i], slots[i], call_args[i]);
		pointers[i] = slots[i];
	}
	set_default(method->return_type, result);
	method_ptrcall(userdata, instance, pointers, result);
	gb_variant_from_type(method->return_type, ret, result);
	GDExtensionBool is_last;
	if (method->return_type == TYPE_OBJECT && is_ref_counted((GDExtensionObjectPtr)result[0])) {
		gb_object_method_bind_ptrcall(ref_counted_unreference, (GDExtensionObjectPtr)result[0], NULL, &is_last);
	}
	gb_destroy(method->return_type, result);
	for (uint32_t i = 0; i < method->argument_count; i++) gb_destroy(method->types[i], slots[i]);
	error->error = GDEXTENSION_CALL_OK;
}

static GDExtensionPropertyInfo property(uint32_t type, StringName *name, StringName *class_name, String *hint, uint32_t hint_code, uint32_t usage) {
	if (type != TYPE_NIL && type < TYPE_VARIANT) return (GDExtensionPropertyInfo){ type, name, class_name, hint_code, hint, usage };
	return (GDExtensionPropertyInfo){ TYPE_NIL, name, class_name, hint_code, hint, usage | PROPERTY_USAGE_NIL_IS_VARIANT };
}

static Class *find_class(StringName name) {
	Class *class = classes;
	while (class && class->name != name) class = class->next;
	return class;
}

void gb_class_register(uint32_t index, const char *name, size_t name_length, const char *parent, size_t parent_length) {
	registered = 1;
	Class *class = calloc(1, sizeof(Class));
	class->name = string_name(name, name_length);
	class->parent = string_name(parent, parent_length);
	class->super = find_class(class->parent);
	class->engine_class = class->super ? class->super->engine_class : class->parent;
	class->depth = class->super ? class->super->depth + 1 : 0;
	class->index = index;
	class->next = classes;
	classes = class;
	GDExtensionClassCreationInfo6 info = {
		.is_exposed = 1,
		.is_runtime = 1,
		.notification_func = class_notification,
		.to_string_func = class_to_string,
		.create_instance_func = class_create,
		.free_instance_func = class_free,
		.get_virtual_call_data_func = find_virtual,
		.call_virtual_with_data_func = virtual_call,
		.class_userdata = class,
	};
	gb_classdb_register_extension_class6(library, &class->name, &class->parent, &info);
}

static StringName prefixed_name(const char *prefix, const char *name, size_t length) {
	size_t prefix_length = strlen(prefix);
	char *text = malloc(prefix_length + length);
	memcpy(text, prefix, prefix_length);
	memcpy(text + prefix_length, name, length);
	StringName result = string_name(text, prefix_length + length);
	free(text);
	return result;
}

static void clear_property_hint(void) {
	if (!has_property_hint) return;
	gb_destroy(GDEXTENSION_VARIANT_TYPE_STRING, &property_hint_string);
	name_free(&property_class_name);
	has_property_hint = 0;
	property_hint_value = 0;
	property_usage_value = 0;
}

void gb_property_hint(uint32_t hint, const char *hint_string, size_t hint_length, const char *class_name, size_t class_length, uint32_t usage) {
	clear_property_hint();
	has_property_hint = 1;
	property_hint_value = hint;
	property_hint_string = 0;
	gb_string_new_with_utf8_chars_and_len2(&property_hint_string, hint_string, (GDExtensionInt)hint_length);
	property_class_name = string_name(class_name, class_length);
	property_usage_value = usage;
}

void gb_property_group_register(const char *name, size_t name_length, const char *prefix, size_t prefix_length) {
	registered = 1;
	String group = 0;
	String pre = 0;
	gb_string_new_with_utf8_chars_and_len2(&group, name, (GDExtensionInt)name_length);
	gb_string_new_with_utf8_chars_and_len2(&pre, prefix, (GDExtensionInt)prefix_length);
	gb_classdb_register_extension_class_property_group(library, &classes->name, &group, &pre);
	gb_destroy(GDEXTENSION_VARIANT_TYPE_STRING, &group);
	gb_destroy(GDEXTENSION_VARIANT_TYPE_STRING, &pre);
}

void gb_property_subgroup_register(const char *name, size_t name_length, const char *prefix, size_t prefix_length) {
	registered = 1;
	String group = 0;
	String pre = 0;
	gb_string_new_with_utf8_chars_and_len2(&group, name, (GDExtensionInt)name_length);
	gb_string_new_with_utf8_chars_and_len2(&pre, prefix, (GDExtensionInt)prefix_length);
	gb_classdb_register_extension_class_property_subgroup(library, &classes->name, &group, &pre);
	gb_destroy(GDEXTENSION_VARIANT_TYPE_STRING, &group);
	gb_destroy(GDEXTENSION_VARIANT_TYPE_STRING, &pre);
}

static void property_register(uint32_t type, const char *name, size_t length, int has_setter) {
	StringName property_name = string_name(name, length);
	StringName getter = prefixed_name("get_", name, length);
	StringName setter = has_setter ? prefixed_name("set_", name, length) : string_name("", 0);
	StringName empty_name = string_name("", 0);
	String empty = 0;
	gb_string_new_with_utf8_chars_and_len2(&empty, "", 0);
	GDExtensionPropertyInfo info = has_property_hint
		? property(type, &property_name, &property_class_name, &property_hint_string, property_hint_value, property_usage_value)
		: property(type, &property_name, &empty_name, &empty, 0, PROPERTY_USAGE_DEFAULT);
	gb_classdb_register_extension_class_property(library, &classes->name, &info, &setter, &getter);
	clear_property_hint();
	name_free(&property_name);
	name_free(&getter);
	name_free(&setter);
	name_free(&empty_name);
	gb_destroy(GDEXTENSION_VARIANT_TYPE_STRING, &empty);
}

void gb_argument_register(const char *name, size_t length, uint32_t type) {
	argument_names = realloc(argument_names, sizeof(StringName) * (argument_count + 1));
	argument_types = realloc(argument_types, sizeof(uint32_t) * (argument_count + 1));
	argument_names[argument_count] = string_name(name, length);
	argument_types[argument_count++] = type;
}

static void clear_defaults(void) {
	for (size_t i = 0; i < default_count; i++) gb_variant_destroy(default_variants + i * 3);
	free(default_variants);
	default_variants = NULL;
	default_count = 0;
}

void gb_defaults_register(const uint64_t *variants, size_t words) {
	clear_defaults();
	default_count = words / 3;
	default_variants = default_count ? malloc(sizeof(uint64_t) * default_count * 3) : NULL;
	for (size_t i = 0; i < default_count; i++) {
		gb_variant_new_copy(default_variants + i * 3, variants + i * 3);
	}
}

static void clear_arguments(void) {
	for (size_t i = 0; i < argument_count; i++) name_free(&argument_names[i]);
	free(argument_names);
	free(argument_types);
	argument_names = NULL;
	argument_types = NULL;
	argument_count = 0;
	clear_defaults();
	clear_property_hint();
}

static void bind_method(Method *method, uint32_t flags) {
	StringName empty_name = string_name("", 0);
	String empty = 0;
	gb_string_new_with_utf8_chars_and_len2(&empty, "", 0);
	GDExtensionPropertyInfo properties[MAX_ARGS + 1];
	GDExtensionClassMethodArgumentMetadata metadata[MAX_ARGS] = { 0 };
	GDExtensionVariantPtr defaults[MAX_ARGS];
	uint32_t count = method->argument_count;
	for (uint32_t i = 0; i < count; i++) properties[i] = property(method->types[i], &argument_names[i], &empty_name, &empty, 0, PROPERTY_USAGE_DEFAULT);
	properties[count] = property(method->return_type, &empty_name, &empty_name, &empty, 0, PROPERTY_USAGE_DEFAULT);
	for (uint32_t i = 0; i < method->default_count; i++) defaults[i] = method->defaults + i * 3;
	GDExtensionClassMethodInfo info = {
		.name = &method->name,
		.method_userdata = method,
		.call_func = method_call,
		.ptrcall_func = method_ptrcall,
		.method_flags = flags,
		.has_return_value = method->return_type != TYPE_VOID,
		.return_value_info = &properties[count],
		.argument_count = count,
		.arguments_info = properties,
		.arguments_metadata = metadata,
		.default_argument_count = method->default_count,
		.default_arguments = method->default_count ? defaults : NULL,
	};
	gb_classdb_register_extension_class_method(library, &classes->name, &info);
	name_free(&empty_name);
	gb_destroy(GDEXTENSION_VARIANT_TYPE_STRING, &empty);
}

void gb_virtual_register(uint32_t index, const char *name, size_t length, uint32_t hash, uint32_t return_type, uint8_t return_is_ref) {
	registered = 1;
	Method *method = calloc(1, sizeof(Method));
	method->class_index = classes->index;
	method->depth = classes->depth;
	method->index = index;
	method->hash = hash;
	method->return_type = return_type;
	method->return_is_ref = return_is_ref;
	method->name = string_name(name, length);
	method->next = classes->virtuals;
	classes->virtuals = method;
	clear_arguments();
}

void gb_method_register(uint32_t member, uint32_t index, const char *name, size_t length, uint32_t return_type) {
	registered = 1;
	Method *method = calloc(1, sizeof(Method));
	method->class_index = classes->index;
	method->depth = classes->depth;
	method->index = index;
	method->argument_count = (uint32_t)argument_count;
	method->return_type = return_type;
	for (size_t i = 0; i < argument_count; i++) method->types[i] = argument_types[i];
	if (member == MEMBER_GETTER || member == MEMBER_READ_ONLY) method->name = prefixed_name("get_", name, length);
	else if (member == MEMBER_SETTER) method->name = prefixed_name("set_", name, length);
	else method->name = string_name(name, length);

	if ((member == MEMBER_METHOD || member == MEMBER_STATIC) && default_count > 0) {
		uint32_t kept = default_count > method->argument_count ? method->argument_count : (uint32_t)default_count;
		for (size_t i = kept; i < default_count; i++) gb_variant_destroy(default_variants + i * 3);
		method->defaults = kept ? default_variants : NULL;
		if (!kept) free(default_variants);
		method->default_count = kept;
		default_variants = NULL;
		default_count = 0;
	}

	Method **list = &classes->methods;
	if (member == MEMBER_VIRTUAL) list = &classes->virtuals;
	else if (member == MEMBER_NOTIFICATION) list = &classes->notification;
	else if (member == MEMBER_TO_STRING) list = &classes->to_string;
	method->next = *list;
	*list = method;
	if (member != MEMBER_VIRTUAL && member != MEMBER_NOTIFICATION && member != MEMBER_TO_STRING) {
		bind_method(method, GDEXTENSION_METHOD_FLAGS_DEFAULT | (member == MEMBER_STATIC ? GDEXTENSION_METHOD_FLAG_STATIC : 0));
	}
	if (member == MEMBER_SETTER) property_register(method->types[0], name, length, 1);
	if (member == MEMBER_READ_ONLY) property_register(return_type, name, length, 0);
	clear_arguments();
}

void gb_signal_register(const char *name, size_t length) {
	registered = 1;
	StringName signal = string_name(name, length);
	StringName empty_name = string_name("", 0);
	String empty = 0;
	gb_string_new_with_utf8_chars_and_len2(&empty, "", 0);
	GDExtensionPropertyInfo *properties = calloc(argument_count + 1, sizeof(GDExtensionPropertyInfo));
	for (size_t i = 0; i < argument_count; i++) properties[i] = property(argument_types[i], &argument_names[i], &empty_name, &empty, 0, PROPERTY_USAGE_DEFAULT);
	gb_classdb_register_extension_class_signal(library, &classes->name, &signal, properties, (GDExtensionInt)argument_count);
	free(properties);
	name_free(&signal);
	name_free(&empty_name);
	gb_destroy(GDEXTENSION_VARIANT_TYPE_STRING, &empty);
	clear_arguments();
}

void gb_constant_register(const char *group, size_t group_length, const char *name, size_t name_length, int64_t value) {
	registered = 1;
	StringName group_name = string_name(group, group_length);
	StringName constant_name = string_name(name, name_length);
	gb_classdb_register_extension_class_integer_constant(library, &classes->name, &group_name, &constant_name, value, 0);
	name_free(&group_name);
	name_free(&constant_name);
}

void gb_signal_emit(uint64_t object, const char *name, size_t length, const uint64_t *variants, size_t words) {
	if (!object) return;
	size_t count = words / 3;
	uint64_t signal[3];
	uint64_t result[3];
	StringName signal_name = string_name(name, length);
	gb_variant_from_type(GDEXTENSION_VARIANT_TYPE_STRING_NAME, signal, &signal_name);
	const void **pointers = malloc(sizeof(void *) * (count + 1));
	pointers[0] = signal;
	for (size_t i = 0; i < count; i++) pointers[i + 1] = variants + i * 3;
	GDExtensionCallError error = { 0 };
	gb_object_method_bind_call(object_emit_signal, (GDExtensionObjectPtr)object, pointers, (GDExtensionInt)count + 1, result, &error);
	gb_variant_destroy(result);
	gb_variant_destroy(signal);
	name_free(&signal_name);
	free(pointers);
}

static inline void packed_init_resize(uint32_t type, void *packed, size_t count) {
	default_constructors[type](packed, NULL);
	if (!count) return;
	int64_t size = (int64_t)count;
	const void *args[1] = { &size };
	int64_t ret = 0;
	packed_resize[type](packed, args, &ret, 1);
}

void gb_packed_byte_from_slice(void *packed, const void *values, size_t count) {
	packed_init_resize(GDEXTENSION_VARIANT_TYPE_PACKED_BYTE_ARRAY, packed, count);
	if (count) memcpy(gb_p_packed_byte_array_operator_index(packed, 0), values, count);
}

void gb_packed_byte_read(const void *packed, void *values, size_t count) {
	if (count) memcpy(values, gb_p_packed_byte_array_operator_index_const(packed, 0), count);
}

void gb_packed_int32_from_slice(void *packed, const void *values, size_t count) {
	packed_init_resize(GDEXTENSION_VARIANT_TYPE_PACKED_INT32_ARRAY, packed, count);
	if (count) memcpy(gb_p_packed_int32_array_operator_index(packed, 0), values, count * 4);
}

void gb_packed_int32_read(const void *packed, void *values, size_t count) {
	if (count) memcpy(values, gb_p_packed_int32_array_operator_index_const(packed, 0), count * 4);
}

void gb_packed_int64_from_slice(void *packed, const void *values, size_t count) {
	packed_init_resize(GDEXTENSION_VARIANT_TYPE_PACKED_INT64_ARRAY, packed, count);
	if (count) memcpy(gb_p_packed_int64_array_operator_index(packed, 0), values, count * 8);
}

void gb_packed_int64_read(const void *packed, void *values, size_t count) {
	if (count) memcpy(values, gb_p_packed_int64_array_operator_index_const(packed, 0), count * 8);
}

void gb_packed_float32_from_slice(void *packed, const void *values, size_t count) {
	packed_init_resize(GDEXTENSION_VARIANT_TYPE_PACKED_FLOAT32_ARRAY, packed, count);
	if (count) memcpy(gb_p_packed_float32_array_operator_index(packed, 0), values, count * 4);
}

void gb_packed_float32_read(const void *packed, void *values, size_t count) {
	if (count) memcpy(values, gb_p_packed_float32_array_operator_index_const(packed, 0), count * 4);
}

void gb_packed_float64_from_slice(void *packed, const void *values, size_t count) {
	packed_init_resize(GDEXTENSION_VARIANT_TYPE_PACKED_FLOAT64_ARRAY, packed, count);
	if (count) memcpy(gb_p_packed_float64_array_operator_index(packed, 0), values, count * 8);
}

void gb_packed_float64_read(const void *packed, void *values, size_t count) {
	if (count) memcpy(values, gb_p_packed_float64_array_operator_index_const(packed, 0), count * 8);
}

void gb_packed_vector2_write(void *packed, const void *values, size_t count) {
	if (count) memcpy(gb_p_packed_vector2_array_operator_index(packed, 0), values, count * 8);
}

void gb_packed_vector2_from_slice(void *packed, const void *values, size_t count) {
	packed_init_resize(GDEXTENSION_VARIANT_TYPE_PACKED_VECTOR2_ARRAY, packed, count);
	if (count) memcpy(gb_p_packed_vector2_array_operator_index(packed, 0), values, count * 8);
}

void gb_packed_vector2_read(const void *packed, void *values, size_t count) {
	if (count) memcpy(values, gb_p_packed_vector2_array_operator_index_const(packed, 0), count * 8);
}

void gb_packed_vector3_from_slice(void *packed, const void *values, size_t count) {
	packed_init_resize(GDEXTENSION_VARIANT_TYPE_PACKED_VECTOR3_ARRAY, packed, count);
	if (count) memcpy(gb_p_packed_vector3_array_operator_index(packed, 0), values, count * 12);
}

void gb_packed_vector3_read(const void *packed, void *values, size_t count) {
	if (count) memcpy(values, gb_p_packed_vector3_array_operator_index_const(packed, 0), count * 12);
}

void gb_packed_vector4_from_slice(void *packed, const void *values, size_t count) {
	packed_init_resize(GDEXTENSION_VARIANT_TYPE_PACKED_VECTOR4_ARRAY, packed, count);
	if (count) memcpy(gb_p_packed_vector4_array_operator_index(packed, 0), values, count * 16);
}

void gb_packed_vector4_read(const void *packed, void *values, size_t count) {
	if (count) memcpy(values, gb_p_packed_vector4_array_operator_index_const(packed, 0), count * 16);
}

void gb_packed_color_from_slice(void *packed, const void *values, size_t count) {
	packed_init_resize(GDEXTENSION_VARIANT_TYPE_PACKED_COLOR_ARRAY, packed, count);
	if (count) memcpy(gb_p_packed_color_array_operator_index(packed, 0), values, count * 16);
}

void gb_packed_color_read(const void *packed, void *values, size_t count) {
	if (count) memcpy(values, gb_p_packed_color_array_operator_index_const(packed, 0), count * 16);
}

static void free_methods(Method *method) {
	while (method) {
		Method *next = method->next;
		name_free(&method->name);
		for (uint32_t i = 0; i < method->default_count; i++) gb_variant_destroy(method->defaults + i * 3);
		free(method->defaults);
		free(method);
		method = next;
	}
}

static void unregister_classes(void) {
	clear_arguments();
	while (classes) {
		Class *class = classes;
		classes = class->next;
		gb_classdb_unregister_extension_class(library, &class->name);
		name_free(&class->name);
		name_free(&class->parent);
		free_methods(class->methods);
		free_methods(class->virtuals);
		free_methods(class->notification);
		free_methods(class->to_string);
		free(class);
	}
}

static int register_next(uint32_t class_index, uint32_t member) {
	Event event = { 0 };
	registered = 0;
	return dispatch(EVENT_REGISTER, class_index, member, NULL, 0, &event) && registered;
}

static void register_classes(void) {
	for (uint32_t class_index = 0; register_next(class_index, NO_INDEX); class_index++) {
		for (uint32_t member = 0; register_next(class_index, member);) member++;
	}
}

static void editor_shutdown(void) {
	if (!live_instances) unregister_classes();
}

static void register_editor_shutdown(void) {
	StringName engine = string_name("Engine", 6);
	StringName is_editor_hint = string_name("is_editor_hint", 14);
	GDExtensionBool in_editor = 0;
	gb_object_method_bind_ptrcall(gb_classdb_get_method_bind(&engine, &is_editor_hint, HASH_ENGINE_IS_EDITOR_HINT), gb_global_get_singleton(&engine), NULL, &in_editor);
	gb_destroy(GDEXTENSION_VARIANT_TYPE_STRING_NAME, &engine);
	gb_destroy(GDEXTENSION_VARIANT_TYPE_STRING_NAME, &is_editor_hint);
	if (!in_editor) return;
	GDExtensionMainLoopCallbacks callbacks = { .shutdown_func = editor_shutdown };
	gb_register_main_loop_callbacks(library, &callbacks);
}

static GDExtensionMethodBindPtr find_method(const char *class_name, const char *name, GDExtensionInt hash) {
	StringName class_key = string_name(class_name, strlen(class_name));
	StringName key = string_name(name, strlen(name));
	GDExtensionMethodBindPtr method = gb_classdb_get_method_bind(&class_key, &key, hash);
	name_free(&class_key);
	name_free(&key);
	return method;
}

static void initialize(void *userdata, GDExtensionInitializationLevel level) {
	if (level != GDEXTENSION_INITIALIZATION_SCENE) return;
	for (int type = 1; type < GDEXTENSION_VARIANT_TYPE_VARIANT_MAX; type++) {
		variant_from_type[type] = gb_get_variant_from_type_constructor(type);
		type_from_variant[type] = gb_get_variant_to_type_constructor(type);
		default_constructors[type] = gb_variant_get_ptr_constructor(type, 0);
		copy_constructors[type] = gb_variant_get_ptr_constructor(type, 1);
		destructors[type] = gb_variant_get_ptr_destructor(type);
	}
	object_notification = find_method("Object", "notification", HASH_OBJECT_NOTIFICATION);
	object_emit_signal = find_method("Object", "emit_signal", HASH_OBJECT_EMIT_SIGNAL);
	ref_counted_init_ref = find_method("RefCounted", "init_ref", HASH_REF_COUNTED_COUNT);
	ref_counted_unreference = find_method("RefCounted", "unreference", HASH_REF_COUNTED_COUNT);
	static const int packed_types[] = {
		GDEXTENSION_VARIANT_TYPE_PACKED_BYTE_ARRAY,
		GDEXTENSION_VARIANT_TYPE_PACKED_INT32_ARRAY,
		GDEXTENSION_VARIANT_TYPE_PACKED_INT64_ARRAY,
		GDEXTENSION_VARIANT_TYPE_PACKED_FLOAT32_ARRAY,
		GDEXTENSION_VARIANT_TYPE_PACKED_FLOAT64_ARRAY,
		GDEXTENSION_VARIANT_TYPE_PACKED_VECTOR2_ARRAY,
		GDEXTENSION_VARIANT_TYPE_PACKED_VECTOR3_ARRAY,
		GDEXTENSION_VARIANT_TYPE_PACKED_VECTOR4_ARRAY,
		GDEXTENSION_VARIANT_TYPE_PACKED_COLOR_ARRAY,
	};
	StringName resize_name = string_name("resize", 6);
	for (size_t i = 0; i < sizeof(packed_types) / sizeof(packed_types[0]); i++) {
		packed_resize[packed_types[i]] = gb_variant_get_ptr_builtin_method(packed_types[i], &resize_name, HASH_PACKED_RESIZE);
	}
	name_free(&resize_name);
	StringName ref_counted = string_name("RefCounted", 10);
	ref_counted_tag = gb_classdb_get_class_tag(&ref_counted);
	name_free(&ref_counted);
	register_editor_shutdown();
	register_classes();
	Event startup = { 0 };
	dispatch(EVENT_STARTUP, NO_INDEX, NO_INDEX, NULL, 0, &startup);
}

static void deinitialize(void *userdata, GDExtensionInitializationLevel level) {
	if (level == GDEXTENSION_INITIALIZATION_SCENE) {
		unregister_classes();
		gb_classes_shutdown();
	}
}

uint8_t gb_start(uint64_t get_proc_address, uint64_t library_handle, uint64_t initialization) {
#ifdef _WIN32
	// Blood registers thread-exit callbacks that can run after Godot releases the DLL.
	HMODULE module;
	if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
			(LPCWSTR)&library, &module)) return 0;
#endif
	if (!gb_interface_load((GDExtensionInterfaceGetProcAddress)get_proc_address)) return 0;
	library = (GDExtensionClassLibraryPtr)library_handle;
	GDExtensionInitialization *result = (GDExtensionInitialization *)initialization;
	result->minimum_initialization_level = GDEXTENSION_INITIALIZATION_SCENE;
	result->initialize = initialize;
	result->deinitialize = deinitialize;
	return 1;
}

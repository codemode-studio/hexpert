#pragma once

// A helper process that names and pictures the window in front, one at a time, since a stuck app can stall accessibility.
// It answers each line of JSON on its input with one on its output, and leaves out protected apps, terminals and windows
// that ask for a password.
namespace AnnotationLook {
int serve();
}

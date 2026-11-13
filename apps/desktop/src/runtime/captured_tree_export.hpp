#pragma once
#include "owned_selected_capture.hpp"
#include "copy_detail/tree_resource_stream.hpp"
namespace stsync::desktop { class HelperCaptureChannel; }
namespace stsync::desktop::snapshot {
// Synchronous backpressure; only historical private leaves are read. This is
// resource delivery, NOT an authenticated source receipt. Caller retains the
// actual parent/admission/lifecycle and binds deliver to HelperCaptureChannel.
bool export_captured_file(const SnapshotTreeEntry&,NativePrivateLeaf&,copy_detail::TreeResourceWriter&,const CaptureStillCurrent&);
bool export_captured_tree(SelectedCaptureResult&,const copy_detail::ResourceEmit&,const CaptureStillCurrent&);
bool export_captured_tree_to_channel(SelectedCaptureResult&,HelperCaptureChannel&,const CaptureStillCurrent&);
}

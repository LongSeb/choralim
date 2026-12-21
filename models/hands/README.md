# Offline hand landmarks

These two unmodified, full-precision ONNX exports come from [OpenCV Zoo at 48b10fa](https://github.com/opencv/opencv_zoo/tree/48b10fa505aeb51fbd127fc60a5c660040e823b7/models). Both model directories specify the [Apache License 2.0](LICENSE). The hand landmark and palm networks originate from Google's [MediaPipe Hands](https://ai.google.dev/edge/mediapipe/solutions/vision/hand_landmarker). OpenCV Zoo converted the TensorFlow Lite models to ONNX.

| Artifact | SHA-256 verified against the source Git LFS pointer |
| --- | --- |
| [palm_detection_mediapipe_2023feb.onnx](https://github.com/opencv/opencv_zoo/blob/48b10fa505aeb51fbd127fc60a5c660040e823b7/models/palm_detection_mediapipe/palm_detection_mediapipe_2023feb.onnx) | `78ff51c38496b7fc8b8ebdb6cc8c1abb02fa6c38427c6848254cdaba57fcce7c` |
| [handpose_estimation_mediapipe_2023feb.onnx](https://github.com/opencv/opencv_zoo/blob/48b10fa505aeb51fbd127fc60a5c660040e823b7/models/handpose_estimation_mediapipe/handpose_estimation_mediapipe_2023feb.onnx) | `db0898ae717b76b075d9bf563af315b29562e11f8df5027a1ef07b02bef6d81c` |

The palm network proposes oriented hand crops. The landmark network estimates 21 joint positions per hand, including the wrist. The confidence score estimates hand presence. These general-purpose models do not identify guitar strings, prove fingertip contact or recognize pitches. Hidden fingertips, foreshortening and fast changes of position can produce wrong estimates. Both models run locally with ONNX Runtime.

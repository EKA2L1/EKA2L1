import SwiftUI

// The save states of the running session, newest first. Picking one loads it.
struct SaveStateList: View {
    let states: [EKA2L1SaveState]
    let onLoad: (EKA2L1SaveState) -> Void
    let onClose: () -> Void

    var body: some View {
        ZStack {
            Color.black.opacity(0.55)
                .ignoresSafeArea()
                .onTapGesture(perform: onClose)
                .accessibilityHidden(true)

            VStack(spacing: 0) {
                header

                if states.isEmpty {
                    Text("state.list.empty")
                        .font(.callout)
                        .foregroundStyle(.secondary)
                        .padding(.horizontal, 20)
                        .padding(.vertical, 32)
                } else {
                    ViewThatFits(in: .vertical) {
                        rows
                        ScrollView { rows }
                    }
                }
            }
            .frame(maxWidth: 420)
            .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 20, style: .continuous))
            .padding(24)
        }
        .environment(\.colorScheme, .dark)
    }

    private var header: some View {
        HStack {
            Text("state.load")
                .font(.headline)
            Spacer()
            Button(action: onClose) {
                Image(systemName: "xmark")
                    .font(.system(size: 14, weight: .bold))
                    .frame(width: 30, height: 30)
                    .background(.white.opacity(0.12), in: Circle())
            }
            .buttonStyle(.plain)
            .accessibilityLabel("common.close")
        }
        .padding(.horizontal, 16)
        .padding(.top, 14)
        .padding(.bottom, 8)
    }

    private var rows: some View {
        VStack(spacing: 8) {
            ForEach(states.reversed(), id: \.identifier) { state in
                row(state)
            }
        }
        .padding(.horizontal, 12)
        .padding(.bottom, 12)
    }

    private func row(_ state: EKA2L1SaveState) -> some View {
        Button {
            onLoad(state)
        } label: {
            HStack(spacing: 12) {
                thumbnail(state)

                VStack(alignment: .leading, spacing: 4) {
                    Text(verbatim: state.date.formatted(date: .omitted, time: .standard))
                        .font(.body.monospacedDigit().weight(.semibold))
                    Text(verbatim: state.date.formatted(.relative(presentation: .named)))
                        .font(.caption)
                        .foregroundStyle(.secondary)
                }

                Spacer(minLength: 0)

                Image(systemName: "chevron.right")
                    .font(.caption.weight(.bold))
                    .foregroundStyle(.tertiary)
            }
            .padding(8)
            .contentShape(Rectangle())
            .background(.white.opacity(0.06), in: RoundedRectangle(cornerRadius: 12, style: .continuous))
        }
        .buttonStyle(.plain)
    }

    private func thumbnail(_ state: EKA2L1SaveState) -> some View {
        ZStack {
            Color.black
            if let image = state.thumbnail {
                Image(uiImage: image)
                    .resizable()
                    .interpolation(.medium)
                    .scaledToFit()
            }
        }
        .frame(width: 112, height: 84)
        .clipShape(RoundedRectangle(cornerRadius: 8, style: .continuous))
        .accessibilityHidden(true)
    }
}
